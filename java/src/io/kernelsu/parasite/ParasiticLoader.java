package io.kernelsu.parasite;

import android.app.Application;
import android.app.Instrumentation;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.system.Os;
import android.system.OsConstants;
import android.util.DisplayMetrics;
import android.util.Log;

import dalvik.system.InMemoryDexClassLoader;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileWriter;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

public final class ParasiticLoader {
    private static final String TAG = "KernelSUParasite";
    private static volatile ParasiticLoader sInstance;

    private final int mApkFd;
    private final String mNativeLibDir;
    private final String mHostPkg;
    private final String mManagerPkg;
    private final String mAppClass;
    private final String mMainActivityClass;
    private final String mHostDataDir;

    private ClassLoader mManagerClassLoader;
    private AssetManager mManagerAssets;
    private Resources mManagerResources;
    private Resources mHostOrigResources;
    private Application mManagerApp;
    private String mHostLaunchActivity;
    private String mHostStubActivity;
    private volatile boolean mInstalled;
    private volatile boolean mProxiesInstalled;

    private ParasiticLoader(
            int apkFd,
            String nativeLibDir,
            String hostPkg,
            String managerPkg,
            String appClass,
            String mainActivityClass,
            String hostDataDir
    ) {
        mApkFd = apkFd;
        mNativeLibDir = nativeLibDir;
        mHostPkg = hostPkg;
        mManagerPkg = managerPkg;
        mAppClass = appClass;
        mMainActivityClass = mainActivityClass;
        mHostDataDir = hostDataDir;
    }

    public static void prepare(
            int apkFd,
            String nativeLibDir,
            String hostPkg,
            String managerPkg,
            String appClass,
            String mainActivityClass,
            String hostDataDir
    ) {
        exemptHiddenApis();
        ParasiticLoader loader = new ParasiticLoader(
                apkFd, nativeLibDir, hostPkg, managerPkg, appClass, mainActivityClass, hostDataDir
        );
        sInstance = loader;
        loader.loadApk();
    }

    public static boolean tryInstall() {
        ParasiticLoader loader = sInstance;
        if (loader == null) return false;
        if (loader.mInstalled) return true;
        return loader.installInternal();
    }

    private static void exemptHiddenApis() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.P) return;
        try {
            Method forName = Class.class.getDeclaredMethod("forName", String.class);
            Method getDeclaredMethod = Class.class.getDeclaredMethod(
                    "getDeclaredMethod", String.class, Class[].class
            );
            Class<?> vmRuntimeCls = (Class<?>) forName.invoke(null, "dalvik.system.VMRuntime");
            Method getRuntime = (Method) getDeclaredMethod.invoke(
                    vmRuntimeCls, "getRuntime", new Class<?>[0]
            );
            Method setExemptions = (Method) getDeclaredMethod.invoke(
                    vmRuntimeCls, "setHiddenApiExemptions", new Class<?>[]{String[].class}
            );
            Object runtime = getRuntime.invoke(null);
            setExemptions.invoke(runtime, (Object) new String[]{"L"});
        } catch (Throwable t) {
            Log.w(TAG, "exemptHiddenApis failed", t);
        }
    }

    void log(String msg) {
        Log.i(TAG, msg);
        appendLog(msg);
    }

    void logError(String msg, Throwable t) {
        Log.e(TAG, msg, t);
        StringWriter sw = new StringWriter();
        t.printStackTrace(new PrintWriter(sw));
        appendLog(msg + "\n" + sw);
    }

    private synchronized void appendLog(String msg) {
        if (mHostDataDir == null || mHostDataDir.isEmpty()) return;
        try {
            File f = new File(mHostDataDir, "cache/bks_parasite.log");
            File parent = f.getParentFile();
            if (parent != null && !parent.exists()) parent.mkdirs();
            if (f.length() > 262144) {
                f.delete();
            }
            try (FileWriter fw = new FileWriter(f, true)) {
                fw.write("[" + System.currentTimeMillis() + "] " + msg + "\n");
            }
        } catch (Throwable ignored) {
        }
    }

    private static ParcelFileDescriptor sKeepAlivePfd;
    private static ParcelFileDescriptor sKeepAliveResPfd;

    private void loadApk() {
        ParcelFileDescriptor pfd = null;
        ParcelFileDescriptor resDup = null;
        try {
            pfd = ParcelFileDescriptor.adoptFd(mApkFd);
            resDup = pfd.dup();

            // Read dex entries from a separate dup so closing ZipInputStream cannot touch resDup.
            List<ByteBuffer> dexList = new ArrayList<>();
            try (ParcelFileDescriptor dexDup = pfd.dup()) {
                Os.lseek(dexDup.getFileDescriptor(), 0, OsConstants.SEEK_SET);
                try (ZipInputStream zis = new ZipInputStream(new FileInputStream(dexDup.getFileDescriptor()))) {
                    byte[] buf = new byte[32768];
                    ZipEntry entry;
                    while ((entry = zis.getNextEntry()) != null) {
                        String name = entry.getName();
                        if (name.startsWith("classes") && name.endsWith(".dex") && !name.contains("/")) {
                            ByteArrayOutputStream baos = new ByteArrayOutputStream();
                            int n;
                            while ((n = zis.read(buf)) > 0) {
                                baos.write(buf, 0, n);
                            }
                            byte[] raw = baos.toByteArray();
                            ByteBuffer direct = ByteBuffer.allocateDirect(raw.length);
                            direct.put(raw);
                            direct.flip();
                            dexList.add(direct);
                        }
                        zis.closeEntry();
                    }
                }
            }

            if (dexList.isEmpty()) {
                throw new IllegalStateException("No classes*.dex found in manager.apk");
            }

            ByteBuffer[] dexBuffers = dexList.toArray(new ByteBuffer[0]);
            ClassLoader bootParent = ClassLoader.getSystemClassLoader();
            String libPath = (mNativeLibDir != null && !mNativeLibDir.isEmpty()) ? mNativeLibDir : null;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                mManagerClassLoader = new InMemoryDexClassLoader(dexBuffers, libPath, bootParent);
            } else {
                mManagerClassLoader = new InMemoryDexClassLoader(dexBuffers, bootParent);
            }

            // Build isolated AssetManager: prefer ApkAssets.loadFromFd, fall back to staged base.apk path.
            AssetManager am = AssetManager.class.getDeclaredConstructor().newInstance();
            boolean resLoaded = false;
            try {
                Os.lseek(resDup.getFileDescriptor(), 0, OsConstants.SEEK_SET);
                Class<?> apkAssetsCls = Class.forName("android.content.res.ApkAssets");
                Method loadFromFd = null;
                for (Method m : apkAssetsCls.getDeclaredMethods()) {
                    if ("loadFromFd".equals(m.getName())) {
                        Class<?>[] pt = m.getParameterTypes();
                        if (pt.length == 4 && pt[0] == FileDescriptor.class && pt[1] == String.class) {
                            loadFromFd = m;
                            break;
                        }
                    }
                }
                if (loadFromFd != null) {
                    Object apkAssets = loadFromFd.invoke(null, resDup.getFileDescriptor(), "base.apk", 0, null);
                    Object arr = java.lang.reflect.Array.newInstance(apkAssetsCls, 1);
                    java.lang.reflect.Array.set(arr, 0, apkAssets);
                    Method setApkAssets = AssetManager.class.getDeclaredMethod("setApkAssets", arr.getClass(), boolean.class);
                    setApkAssets.setAccessible(true);
                    setApkAssets.invoke(am, arr, false);
                    resLoaded = true;
                }
            } catch (Throwable fdErr) {
                log("loadFromFd failed, trying staged base.apk: " + fdErr);
            }

            if (!resLoaded && mNativeLibDir != null && !mNativeLibDir.isEmpty()) {
                String stagedApk = new File(mNativeLibDir, "base.apk").getAbsolutePath();
                Method addAssetPath = AssetManager.class.getDeclaredMethod("addAssetPath", String.class);
                addAssetPath.setAccessible(true);
                int cookie = (Integer) addAssetPath.invoke(am, stagedApk);
                if (cookie == 0) {
                    throw new IllegalStateException("addAssetPath returned 0 for " + stagedApk);
                }
                log("Loaded resources via staged base.apk cookie=" + cookie);
                resLoaded = true;
            }
            if (!resLoaded) {
                throw new IllegalStateException("Failed to load manager resources");
            }
            // Append root_assets.apk after base.apk so assets/main.jar resolves to our
            // parasite-aware RootServerMain without modifying base.apk.
            if (mNativeLibDir != null && !mNativeLibDir.isEmpty()) {
                File rootAssets = new File(mNativeLibDir, "root_assets.apk");
                if (rootAssets.isFile()) {
                    try {
                        Method addAssetPath = AssetManager.class.getDeclaredMethod("addAssetPath", String.class);
                        addAssetPath.setAccessible(true);
                        int rc = (Integer) addAssetPath.invoke(am, rootAssets.getAbsolutePath());
                        int jarLen = -1;
                        try (java.io.InputStream is = am.open("main.jar")) {
                            byte[] tmp = new byte[4096];
                            int total = 0;
                            int n;
                            while ((n = is.read(tmp)) > 0) total += n;
                            jarLen = total;
                        } catch (Throwable ignored) {
                        }
                        log("Loaded root_assets.apk cookie=" + rc + " main.jar=" + jarLen + "B");
                    } catch (Throwable t) {
                        logError("Failed to overlay root_assets.apk", t);
                    }
                }
            }
            mManagerAssets = am;

            Resources sysRes = Resources.getSystem();
            DisplayMetrics dm = sysRes.getDisplayMetrics();
            Configuration cfg = sysRes.getConfiguration();
            mManagerResources = new Resources(am, dm, cfg);

            log("Loaded manager.apk dexCount=" + dexBuffers.length + " pkg=" + mManagerPkg + " native=" + mNativeLibDir);
        } catch (Throwable t) {
            logError("loadApk failed", t);
        }
        if (pfd != null) sKeepAlivePfd = pfd;
        if (resDup != null) sKeepAliveResPfd = resDup;
    }

    private synchronized boolean installInternal() {
        if (mInstalled) return true;
        try {
            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Method currentAt = atCls.getDeclaredMethod("currentActivityThread");
            Object at = currentAt.invoke(null);
            if (at == null) return false;

            Field fInst = atCls.getDeclaredField("mInstrumentation");
            fInst.setAccessible(true);
            Instrumentation origInst = (Instrumentation) fInst.get(at);
            if (origInst == null) return false;

            if (!(origInst instanceof ParasiticInstrumentation)) {
                fInst.set(at, new ParasiticInstrumentation(origInst, this));
            }

            if (!mProxiesInstalled) {
                installPackageManagerProxy(atCls);
                installActivityTaskManagerProxy();
                mProxiesInstalled = true;
            }

            mInstalled = true;
            log("ParasiticInstrumentation installed for host=" + mHostPkg);
            return true;
        } catch (Throwable t) {
            logError("installInternal failed", t);
            return false;
        }
    }

    private void resolveHostLaunchActivity(Context context) {
        if (mHostLaunchActivity != null || context == null) return;
        try {
            if (mHostOrigResources == null) {
                Resources res = context.getResources();
                if (res != null && res != mManagerResources) {
                    mHostOrigResources = res;
                }
            }
            PackageManager pm = context.getPackageManager();
            Intent launch = pm.getLaunchIntentForPackage(mHostPkg);
            if (launch != null && launch.getComponent() != null) {
                mHostLaunchActivity = launch.getComponent().getClassName();
                log("Resolved host launch activity=" + mHostLaunchActivity);
            }
            resolveHostStubActivity(pm);
        } catch (Throwable t) {
            logError("resolveHostLaunchActivity failed", t);
        }
    }

    private void resolveHostStubActivity(PackageManager pm) {
        if (mHostStubActivity != null || mHostLaunchActivity == null || pm == null) return;
        try {
            PackageInfo pi = pm.getPackageInfo(mHostPkg, PackageManager.GET_ACTIVITIES);
            ActivityInfo[] activities = pi != null ? pi.activities : null;
            if (activities == null || activities.length == 0) {
                mHostStubActivity = mHostLaunchActivity;
                return;
            }
            ActivityInfo launchInfo = null;
            for (ActivityInfo ai : activities) {
                if (ai != null && mHostLaunchActivity.equals(ai.name)) {
                    launchInfo = ai;
                    break;
                }
            }
            if (launchInfo != null && launchInfo.launchMode == ActivityInfo.LAUNCH_MULTIPLE) {
                mHostStubActivity = mHostLaunchActivity;
                log("Using host launch activity as stub (launchMode=0)");
                return;
            }
            int launchMode = launchInfo != null ? launchInfo.launchMode : -1;
            // Use saved host Resources instead of pm.getResourcesForApplication(mHostPkg),
            // because our sPackageManager proxy redirects getApplicationInfo(mHostPkg) to manager APK.
            Resources hostRes = (mHostOrigResources != null && mHostOrigResources != mManagerResources)
                    ? mHostOrigResources
                    : null;
            android.util.TypedValue tv = new android.util.TypedValue();
            ActivityInfo best = null;
            int bestScore = -1;
            for (ActivityInfo ai : activities) {
                if (ai == null || ai.name == null || ai.name.isEmpty()) continue;
                // Hosts with singleTop/singleTask/singleInstance launchers route rewritten
                // secondary intents (e.g. WebUIActivity) to onNewIntent() instead of newActivity().
                if (ai.launchMode != ActivityInfo.LAUNCH_MULTIPLE) continue;
                if (ai.processName != null && !ai.processName.isEmpty() && !mHostPkg.equals(ai.processName)) continue;
                int state;
                try {
                    state = pm.getComponentEnabledSetting(new ComponentName(mHostPkg, ai.name));
                } catch (Throwable ignored) {
                    state = PackageManager.COMPONENT_ENABLED_STATE_DEFAULT;
                }
                if (state == PackageManager.COMPONENT_ENABLED_STATE_DISABLED
                        || state == PackageManager.COMPONENT_ENABLED_STATE_DISABLED_USER
                        || state == PackageManager.COMPONENT_ENABLED_STATE_DISABLED_UNTIL_USED) {
                    continue;
                }
                if (state == PackageManager.COMPONENT_ENABLED_STATE_DEFAULT && !ai.enabled) continue;

                boolean isNoDisplay = false;
                boolean isTranslucent = false;
                if (hostRes != null && ai.getThemeResource() != 0) {
                    try {
                        Resources.Theme t = hostRes.newTheme();
                        t.applyStyle(ai.getThemeResource(), true);
                        if (t.resolveAttribute(android.R.attr.windowNoDisplay, tv, true) && tv.data != 0) {
                            isNoDisplay = true;
                        }
                        if (t.resolveAttribute(android.R.attr.windowIsTranslucent, tv, true) && tv.data != 0) {
                            isTranslucent = true;
                        }
                    } catch (Throwable ignored) {
                    }
                }
                if (isNoDisplay) continue;

                int score = 0;
                if (!ai.name.equals(mHostLaunchActivity)) score += 100;
                if ((ai.flags & ActivityInfo.FLAG_NO_HISTORY) == 0) score += 40;
                if (!isTranslucent) score += 25;
                if ((ai.flags & ActivityInfo.FLAG_FINISH_ON_TASK_LAUNCH) == 0) score += 20;
                if (ai.documentLaunchMode == ActivityInfo.DOCUMENT_LAUNCH_NONE
                        || ai.documentLaunchMode == ActivityInfo.DOCUMENT_LAUNCH_INTO_EXISTING) {
                    score += 20;
                }
                if (ai.taskAffinity == null || ai.taskAffinity.equals(mHostPkg)) score += 15;
                int ori = ai.screenOrientation;
                if (ori != ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
                        && ori != ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                        && ori != ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE
                        && ori != ActivityInfo.SCREEN_ORIENTATION_USER_LANDSCAPE) {
                    score += 15;
                }
                if ((ai.flags & ActivityInfo.FLAG_EXCLUDE_FROM_RECENTS) == 0) score += 5;
                if (ai.name.contains("NoDisplay") || ai.name.contains("WXEntry")
                        || ai.name.contains("WXPayEntry") || ai.name.contains("Shortcut")) {
                    score -= 30;
                }

                if (score > bestScore) {
                    bestScore = score;
                    best = ai;
                }
            }
            if (best != null) {
                mHostStubActivity = best.name;
                log("Resolved host stub activity=" + mHostStubActivity
                        + " (launcher launchMode=" + launchMode + " score=" + bestScore + ")");
            } else {
                mHostStubActivity = mHostLaunchActivity;
                log("No LAUNCH_MULTIPLE stub found (launcher launchMode=" + launchMode + "), falling back to launcher");
            }
        } catch (Throwable t) {
            mHostStubActivity = mHostLaunchActivity;
            logError("resolveHostStubActivity failed", t);
        }
    }

    private void installPackageManagerProxy(Class<?> atCls) {
        try {
            Field fPm = atCls.getDeclaredField("sPackageManager");
            fPm.setAccessible(true);
            final Object origPm = fPm.get(null);
            if (origPm == null) return;

            Class<?> iPmCls = Class.forName("android.content.pm.IPackageManager");
            Object proxy = Proxy.newProxyInstance(
                    iPmCls.getClassLoader(),
                    new Class<?>[]{iPmCls},
                    new InvocationHandler() {
                        @Override
                        public Object invoke(Object p, Method method, Object[] args) throws Throwable {
                            String name = method.getName();
                            if ("getComponentEnabledSetting".equals(name) && args != null && args.length >= 1) {
                                if (args[0] instanceof ComponentName) {
                                    ComponentName cn = (ComponentName) args[0];
                                    if (isManagerClassName(cn.getClassName())) {
                                        return PackageManager.COMPONENT_ENABLED_STATE_DEFAULT;
                                    }
                                }
                            }
                            if ("getApplicationInfo".equals(name) && args != null && args.length >= 1) {
                                if (mHostPkg.equals(args[0])) {
                                    ApplicationInfo ai = (ApplicationInfo) method.invoke(origPm, args);
                                    return cloneAppInfo(ai);
                                }
                            }
                            try {
                                return method.invoke(origPm, args);
                            } catch (java.lang.reflect.InvocationTargetException e) {
                                throw e.getCause();
                            }
                        }
                    }
            );
            fPm.set(null, proxy);
        } catch (Throwable t) {
            logError("installPackageManagerProxy failed", t);
        }
    }

    private void installActivityTaskManagerProxy() {
        try {
            Class<?> atmCls = Class.forName("android.app.ActivityTaskManager");
            Field fSingleton = atmCls.getDeclaredField("IActivityTaskManagerSingleton");
            fSingleton.setAccessible(true);
            Object singleton = fSingleton.get(null);
            if (singleton == null) return;

            Class<?> singletonCls = Class.forName("android.util.Singleton");
            Method getMethod = singletonCls.getDeclaredMethod("get");
            getMethod.setAccessible(true);
            final Object origAtm = getMethod.invoke(singleton);
            if (origAtm == null) return;

            Field fInstance = singletonCls.getDeclaredField("mInstance");
            fInstance.setAccessible(true);

            Class<?> iAtmCls = Class.forName("android.app.IActivityTaskManager");
            Object proxy = Proxy.newProxyInstance(
                    iAtmCls.getClassLoader(),
                    new Class<?>[]{iAtmCls},
                    new InvocationHandler() {
                        @Override
                        public Object invoke(Object p, Method method, Object[] args) throws Throwable {
                            if (method.getName().startsWith("startActivity") && args != null) {
                                for (Object arg : args) {
                                    if (arg instanceof Intent) {
                                        rewriteIntentIfNeeded((Intent) arg);
                                        break;
                                    }
                                }
                            }
                            try {
                                return method.invoke(origAtm, args);
                            } catch (java.lang.reflect.InvocationTargetException e) {
                                throw e.getCause();
                            }
                        }
                    }
            );
            fInstance.set(singleton, proxy);
        } catch (Throwable t) {
            logError("installActivityTaskManagerProxy failed", t);
        }
    }

    private void rewriteIntentIfNeeded(Intent intent) {
        ComponentName cn = intent.getComponent();
        if (cn == null) return;
        String clsName = cn.getClassName();
        if (!isManagerClassName(clsName)) return;
        if (mHostLaunchActivity == null || mHostLaunchActivity.isEmpty()) return;
        String stub = (clsName.equals(mMainActivityClass) || mHostStubActivity == null || mHostStubActivity.isEmpty())
                ? mHostLaunchActivity
                : mHostStubActivity;
        if (mHostPkg.equals(cn.getPackageName()) && stub.equals(clsName)) return;

        if (intent.getPackage() != null && mManagerPkg != null && mManagerPkg.equals(intent.getPackage())) {
            intent.setPackage(mHostPkg);
        }
        intent.putExtra(ParasiticInstrumentation.EXTRA_TARGET, clsName);
        intent.setComponent(new ComponentName(mHostPkg, stub));
    }

    boolean isManagerClassName(String clsName) {
        if (clsName == null || mManagerClassLoader == null) return false;
        if (clsName.equals(mHostLaunchActivity) || clsName.equals(mHostStubActivity)) return false;
        try {
            mManagerClassLoader.loadClass(clsName);
            return true;
        } catch (Throwable ignored) {
            return false;
        }
    }

    boolean isManagerObject(Object obj) {
        if (obj == null || mManagerClassLoader == null) return false;
        return obj.getClass().getClassLoader() == mManagerClassLoader;
    }

    ApplicationInfo cloneAppInfo(ApplicationInfo orig) {
        if (orig == null) return null;
        ApplicationInfo copy = new ApplicationInfo(orig);
        copy.flags |= ApplicationInfo.FLAG_HARDWARE_ACCELERATED;
        if (mNativeLibDir != null && !mNativeLibDir.isEmpty()) {
            copy.nativeLibraryDir = mNativeLibDir;
            File stagedApk = new File(mNativeLibDir, "base.apk");
            if (stagedApk.isFile()) {
                String path = stagedApk.getAbsolutePath();
                copy.sourceDir = path;
                copy.publicSourceDir = path;
                copy.splitSourceDirs = null;
                copy.splitPublicSourceDirs = null;
            }
        }
        return copy;
    }

    ParasiticContext createParasiticContext(Context base) {
        if (base == null || mManagerResources == null || mManagerAssets == null || mManagerClassLoader == null) {
            return null;
        }
        syncResourcesWithBase(base);
        resolveHostLaunchActivity(base);
        return new ParasiticContext(
                base,
                mManagerResources,
                mManagerAssets,
                mManagerClassLoader,
                cloneAppInfo(base.getApplicationInfo())
        );
    }

    void clearHostProviders() {
        try {
            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Method currentAt = atCls.getDeclaredMethod("currentActivityThread");
            Object at = currentAt.invoke(null);
            if (at == null) return;
            Field fBound = atCls.getDeclaredField("mBoundApplication");
            fBound.setAccessible(true);
            Object bound = fBound.get(at);
            if (bound == null) return;
            Field fProviders = bound.getClass().getDeclaredField("providers");
            fProviders.setAccessible(true);
            Object cur = fProviders.get(bound);
            if (cur instanceof List<?>) {
                int count = ((List<?>) cur).size();
                fProviders.set(bound, new ArrayList<>());
                if (count > 0) log("Skipped " + count + " host ContentProvider(s)");
            }
        } catch (Throwable t) {
            logError("clearHostProviders failed", t);
        }
    }

    private void setFieldIfExists(Object obj, String fieldName, Object value) {
        if (obj == null) return;
        Class<?> cur = obj.getClass();
        while (cur != null) {
            try {
                Field f = cur.getDeclaredField(fieldName);
                f.setAccessible(true);
                f.set(obj, value);
                return;
            } catch (NoSuchFieldException ignored) {
                cur = cur.getSuperclass();
            } catch (Throwable t) {
                log("setField " + fieldName + " failed: " + t);
                return;
            }
        }
    }

    private Object getFieldIfExists(Object obj, String fieldName) {
        if (obj == null) return null;
        Class<?> cur = obj.getClass();
        while (cur != null) {
            try {
                Field f = cur.getDeclaredField(fieldName);
                f.setAccessible(true);
                return f.get(obj);
            } catch (NoSuchFieldException ignored) {
                cur = cur.getSuperclass();
            } catch (Throwable ignored) {
                return null;
            }
        }
        return null;
    }

    void syncResourcesWithBase(Context base) {
        if (mManagerResources == null) return;
        try {
            DisplayMetrics curDm = mManagerResources.getDisplayMetrics();
            if (curDm != null && curDm.widthPixels > 0 && curDm.heightPixels > 0) {
                return;
            }
            DisplayMetrics srcDm = null;
            Configuration srcCfg = null;
            Resources[] candidates = new Resources[]{
                    (base != null && base.getResources() != mManagerResources) ? base.getResources() : null,
                    (mHostOrigResources != null && mHostOrigResources != mManagerResources) ? mHostOrigResources : null,
                    Resources.getSystem()
            };
            for (Resources r : candidates) {
                if (r == null) continue;
                DisplayMetrics d = r.getDisplayMetrics();
                if (d != null && d.widthPixels > 0 && d.heightPixels > 0) {
                    srcDm = d;
                    srcCfg = r.getConfiguration();
                    break;
                }
            }
            if (srcDm == null && base != null) {
                try {
                    android.hardware.display.DisplayManager dmSvc =
                            (android.hardware.display.DisplayManager) base.getSystemService(Context.DISPLAY_SERVICE);
                    android.view.Display disp = dmSvc != null ? dmSvc.getDisplay(android.view.Display.DEFAULT_DISPLAY) : null;
                    if (disp != null) {
                        DisplayMetrics realDm = new DisplayMetrics();
                        disp.getRealMetrics(realDm);
                        if (realDm.widthPixels > 0 && realDm.heightPixels > 0) {
                            srcDm = realDm;
                            srcCfg = (mHostOrigResources != null) ? mHostOrigResources.getConfiguration() : Resources.getSystem().getConfiguration();
                        }
                    }
                } catch (Throwable ignored) {
                }
            }
            if (srcDm != null) {
                DisplayMetrics dmCopy = new DisplayMetrics();
                dmCopy.setTo(srcDm);
                Configuration cfgCopy = new Configuration();
                if (srcCfg != null) cfgCopy.setTo(srcCfg);
                mManagerResources.updateConfiguration(cfgCopy, dmCopy);
                log("Synced manager Resources dm=" + dmCopy.widthPixels + "x" + dmCopy.heightPixels
                        + " dpi=" + dmCopy.densityDpi + " ldir=" + cfgCopy.getLayoutDirection());
            }
        } catch (Throwable t) {
            logError("syncResourcesWithBase failed", t);
        }
    }

    private void patchHostLoadedApk(Context base) {
        if (base == null || mManagerResources == null) return;
        // Capture host resources before replacing ContextImpl.mResources so mManagerResources
        // does not stay stuck with 0x0 DisplayMetrics from early Zygote prepare().
        Resources origRes = base.getResources();
        if (origRes != null && origRes != mManagerResources) {
            mHostOrigResources = origRes;
        }
        syncResourcesWithBase(base);
        // libsu's Utils.getContext() unwraps ContextWrapper down to raw ContextImpl,
        // bypassing ParasiticContext. Patch ContextImpl/LoadedApk so getResources(),
        // createDeviceProtectedStorageContext(), and assets/main.jar resolve to the parasite.
        try {
            Context raw = base;
            while (raw instanceof android.content.ContextWrapper) {
                Context next = ((android.content.ContextWrapper) raw).getBaseContext();
                if (next == null || next == raw) break;
                raw = next;
            }
            setFieldIfExists(raw, "mResources", mManagerResources);

            String stagedApk = null;
            if (mNativeLibDir != null && !mNativeLibDir.isEmpty()) {
                File f = new File(mNativeLibDir, "base.apk");
                if (f.isFile()) stagedApk = f.getAbsolutePath();
            }

            Object loadedApk = getFieldIfExists(raw, "mPackageInfo");
            if (loadedApk != null) {
                setFieldIfExists(loadedApk, "mResources", mManagerResources);
                if (stagedApk != null) {
                    setFieldIfExists(loadedApk, "mAppDir", stagedApk);
                    setFieldIfExists(loadedApk, "mResDir", stagedApk);
                    setFieldIfExists(loadedApk, "mSplitAppDirs", null);
                    setFieldIfExists(loadedApk, "mSplitResDirs", null);
                }
                if (mNativeLibDir != null && !mNativeLibDir.isEmpty()) {
                    setFieldIfExists(loadedApk, "mLibDir", mNativeLibDir);
                }
                Object origAi = getFieldIfExists(loadedApk, "mApplicationInfo");
                if (origAi instanceof ApplicationInfo) {
                    setFieldIfExists(loadedApk, "mApplicationInfo", cloneAppInfo((ApplicationInfo) origAi));
                }
                log("Patched LoadedApk mResources/mAppDir/mResDir");
            }
        } catch (Throwable t) {
            logError("patchHostLoadedApk failed", t);
        }
    }

    Application createManagerApplication(Context base) {
        if (mManagerApp != null) return mManagerApp;
        if (mManagerClassLoader == null || mAppClass == null || mAppClass.isEmpty()) return null;
        try {
            clearHostProviders();
            patchHostLoadedApk(base);
            resolveHostLaunchActivity(base);
            ParasiticContext pCtx = createParasiticContext(base);
            Class<?> appCls = mManagerClassLoader.loadClass(mAppClass);
            Constructor<?> ctor = appCls.getDeclaredConstructor();
            ctor.setAccessible(true);
            Application app = (Application) ctor.newInstance();
            Method attach = Application.class.getDeclaredMethod("attach", Context.class);
            attach.setAccessible(true);
            attach.invoke(app, pCtx);
            mManagerApp = app;
            log("Created manager Application=" + mAppClass);
            return app;
        } catch (Throwable t) {
            logError("createManagerApplication failed", t);
            return null;
        }
    }

    void ensureManagerApplication(Context base) {
        if (mManagerApp != null) return;
        Application app = createManagerApplication(base);
        if (app != null) {
            try {
                app.onCreate();
                log("Initialized manager Application lazily");
            } catch (Throwable t) {
                logError("lazy app.onCreate failed", t);
            }
        }
    }

    ClassLoader getManagerClassLoader() {
        return mManagerClassLoader;
    }

    Resources getManagerResources() {
        return mManagerResources;
    }

    Application getManagerApplication() {
        return mManagerApp;
    }

    String getMainActivityClass() {
        return mMainActivityClass;
    }

    String getManagerPackageName() {
        return mManagerPkg;
    }

    int resolveManagerTheme(boolean isWebUi) {
        if (mManagerResources == null) return 0;
        String[] candidates = isWebUi
                ? new String[]{"Theme.KernelSU.WebUI", "Theme.KernelSU.Starting", "Theme.KernelSU"}
                : new String[]{"Theme.KernelSU.Starting", "Theme.KernelSU"};
        String[] pkgs = (mManagerPkg != null && !mManagerPkg.isEmpty())
                ? new String[]{mManagerPkg, "me.weishu.kernelsu"}
                : new String[]{"me.weishu.kernelsu"};
        for (String pkg : pkgs) {
            for (String name : candidates) {
                int id = mManagerResources.getIdentifier(name, "style", pkg);
                if (id != 0) return id;
            }
        }
        return 0;
    }
}
