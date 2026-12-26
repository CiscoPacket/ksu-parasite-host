package io.bakasu.parasite;

import android.app.Application;
import android.app.Instrumentation;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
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
    private static final String TAG = "BakaSUParasite";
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
    private Application mManagerApp;
    private String mHostLaunchActivity;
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

    private void loadApk() {
        ParcelFileDescriptor pfd = null;
        try {
            pfd = ParcelFileDescriptor.adoptFd(mApkFd);
            FileDescriptor fd = pfd.getFileDescriptor();
            Os.lseek(fd, 0, OsConstants.SEEK_SET);

            List<ByteBuffer> dexList = new ArrayList<>();
            try (ZipInputStream zis = new ZipInputStream(new FileInputStream(fd))) {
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

            // Build isolated AssetManager from the same APK descriptor.
            ParcelFileDescriptor resDup = pfd.dup();
            Os.lseek(resDup.getFileDescriptor(), 0, OsConstants.SEEK_SET);
            AssetManager am = AssetManager.class.getDeclaredConstructor().newInstance();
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
            if (loadFromFd == null) {
                throw new NoSuchMethodException("ApkAssets.loadFromFd(fd, name, flags, provider)");
            }
            Object apkAssets = loadFromFd.invoke(null, resDup.getFileDescriptor(), "base.apk", 0, null);
            Object arr = java.lang.reflect.Array.newInstance(apkAssetsCls, 1);
            java.lang.reflect.Array.set(arr, 0, apkAssets);
            Method setApkAssets = AssetManager.class.getDeclaredMethod("setApkAssets", arr.getClass(), boolean.class);
            setApkAssets.setAccessible(true);
            setApkAssets.invoke(am, arr, false);
            mManagerAssets = am;

            Resources sysRes = Resources.getSystem();
            DisplayMetrics dm = sysRes.getDisplayMetrics();
            Configuration cfg = sysRes.getConfiguration();
            mManagerResources = new Resources(am, dm, cfg);

            log("Loaded manager.apk dexCount=" + dexBuffers.length + " pkg=" + mManagerPkg + " native=" + mNativeLibDir);
        } catch (Throwable t) {
            logError("loadApk failed", t);
        }
        // Keep pfd referenced intentionally so ApkAssets fd stays open for process lifetime.
        if (pfd != null) {
            sKeepAlivePfd = pfd;
        }
    }

    private static ParcelFileDescriptor sKeepAlivePfd;

    private boolean installInternal() {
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
            Intent launch = context.getPackageManager().getLaunchIntentForPackage(mHostPkg);
            if (launch != null && launch.getComponent() != null) {
                mHostLaunchActivity = launch.getComponent().getClassName();
                log("Resolved host launch activity=" + mHostLaunchActivity);
            }
        } catch (Throwable t) {
            logError("resolveHostLaunchActivity failed", t);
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
        if (mHostPkg.equals(cn.getPackageName()) && mHostLaunchActivity.equals(clsName)) return;

        intent.putExtra(ParasiticInstrumentation.EXTRA_TARGET, clsName);
        intent.setComponent(new ComponentName(mHostPkg, mHostLaunchActivity));
    }

    boolean isManagerClassName(String clsName) {
        if (clsName == null || mManagerClassLoader == null) return false;
        if (clsName.equals(mHostLaunchActivity)) return false;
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
        if (mNativeLibDir != null && !mNativeLibDir.isEmpty()) {
            copy.nativeLibraryDir = mNativeLibDir;
        }
        return copy;
    }

    ParasiticContext createParasiticContext(Context base) {
        if (base == null || mManagerResources == null || mManagerAssets == null || mManagerClassLoader == null) {
            return null;
        }
        resolveHostLaunchActivity(base);
        return new ParasiticContext(
                base,
                mManagerResources,
                mManagerAssets,
                mManagerClassLoader,
                cloneAppInfo(base.getApplicationInfo())
        );
    }

    Application createManagerApplication(Context base) {
        if (mManagerApp != null) return mManagerApp;
        if (mManagerClassLoader == null || mAppClass == null || mAppClass.isEmpty()) return null;
        try {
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
}
