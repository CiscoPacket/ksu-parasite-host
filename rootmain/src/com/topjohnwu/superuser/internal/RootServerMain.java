package com.topjohnwu.superuser.internal;

import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.pm.ApplicationInfo;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.os.UserHandle;
import android.util.DisplayMetrics;
import android.util.Log;

import dalvik.system.PathClassLoader;

import java.io.File;
import java.io.FileWriter;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.lang.reflect.Constructor;
import java.lang.reflect.Method;
import java.util.concurrent.Callable;

public final class RootServerMain extends ContextWrapper implements Callable<Object> {
    private static final String TAG = "KernelSUParasite";
    private static final String DESCRIPTOR = "com.topjohnwu.superuser.internal.IRootServiceManager";
    private static final String FALLBACK_APK = "/data/adb/kernelsu_parasite/manager.apk";
    private static final String FALLBACK_LIB_DIR = "/data/adb/kernelsu_parasite/native/arm64-v8a";
    private static final String LOG_PATH = "/data/adb/kernelsu_parasite/parasite.log";

    private static final Method sGetService;
    private static final Method sAttachBaseContext;

    static {
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            sGetService = sm.getDeclaredMethod("getService", String.class);
            sAttachBaseContext = ContextWrapper.class.getDeclaredMethod("attachBaseContext", Context.class);
            sAttachBaseContext.setAccessible(true);
        } catch (Exception e) {
            throw new RuntimeException(e);
        }
    }

    private final int mUid;
    private final boolean mIsDaemon;

    private RootServerMain(String[] args) throws Exception {
        super(null);
        ComponentName component = ComponentName.unflattenFromString(args[0]);
        if (component == null) {
            throw new IllegalArgumentException("Invalid component: " + args[0]);
        }
        int uid = Integer.parseInt(args[1]);
        mUid = uid;
        String action = args[2];
        boolean isDaemon;
        boolean isStop;
        if ("daemon".equals(action)) {
            isDaemon = true;
            isStop = false;
        } else if ("stop".equals(action)) {
            isDaemon = true;
            isStop = true;
        } else if ("start".equals(action)) {
            isDaemon = false;
            isStop = false;
        } else {
            throw new IllegalArgumentException("Unknown action: " + action);
        }
        mIsDaemon = isDaemon;

        if (isDaemon) {
            String pkg = component.getPackageName();
            IBinder binder = (IBinder) sGetService.invoke(null, "libsu-" + pkg);
            if (binder == null) {
                if (isStop) {
                    System.exit(0);
                }
            } else {
                try {
                    if (isStop) {
                        sendStop(binder, component, uid);
                    } else {
                        sendConnect(binder, uid);
                    }
                    System.exit(0);
                } catch (Throwable t) {
                    if (isStop) {
                        System.exit(0);
                    }
                    logError("Existing libsu daemon txn failed, starting fresh", t);
                }
            }
        }

        int userId = uid / 100000;
        String pkg = component.getPackageName();
        Class<?> atCls = Class.forName("android.app.ActivityThread");
        Object systemThread = atCls.getMethod("systemMain").invoke(null);
        Context systemCtx = (Context) atCls.getMethod("getSystemContext").invoke(systemThread);

        Context hostCtx = createHostContext(systemCtx, pkg, userId);

        String stagedDir = "/data/user/" + userId + "/" + pkg + "/code_cache/.bks_n";
        String apkPath = stagedDir + "/base.apk";
        if (!new File(apkPath).isFile()) {
            apkPath = FALLBACK_APK;
            stagedDir = FALLBACK_LIB_DIR;
        }
        if (!new File(apkPath).isFile()) {
            throw new IllegalStateException("Manager APK not found for RootServerMain: " + apkPath);
        }

        String libDir = new File(stagedDir).isDirectory() ? stagedDir : null;
        ClassLoader mgrCl = new PathClassLoader(apkPath, libDir, ClassLoader.getSystemClassLoader());

        AssetManager am = AssetManager.class.getDeclaredConstructor().newInstance();
        Method addAssetPath = AssetManager.class.getDeclaredMethod("addAssetPath", String.class);
        addAssetPath.setAccessible(true);
        int cookie = (Integer) addAssetPath.invoke(am, apkPath);
        if (cookie == 0) {
            log("Warning: addAssetPath returned 0 for " + apkPath);
        }

        Resources sysRes = systemCtx.getResources();
        DisplayMetrics dm = sysRes.getDisplayMetrics();
        Configuration cfg = sysRes.getConfiguration();
        Resources mgrRes = new Resources(am, dm, cfg);

        ApplicationInfo appInfo = new ApplicationInfo(hostCtx.getApplicationInfo());
        appInfo.sourceDir = apkPath;
        appInfo.publicSourceDir = apkPath;
        appInfo.splitSourceDirs = null;
        appInfo.splitPublicSourceDirs = null;
        if (libDir != null) {
            appInfo.nativeLibraryDir = libDir;
        }

        Context wrapped = new ManagerContextWrapper(hostCtx, mgrCl, mgrRes, am, appInfo);
        attachBaseContext(wrapped);

        Class<?> serviceCls = mgrCl.loadClass(component.getClassName());
        Constructor<?> ctor = serviceCls.getDeclaredConstructor();
        ctor.setAccessible(true);
        Object service = ctor.newInstance();
        sAttachBaseContext.invoke(service, this);
        log("RootServerMain attached " + component.flattenToString() + " apk=" + apkPath);
    }

    private static Context createHostContext(Context systemCtx, String pkg, int userId) throws Exception {
        try {
            UserHandle user;
            try {
                Method of = UserHandle.class.getDeclaredMethod("of", int.class);
                user = (UserHandle) of.invoke(null, userId);
            } catch (NoSuchMethodException ignored) {
                Constructor<UserHandle> ctor = UserHandle.class.getDeclaredConstructor(int.class);
                ctor.setAccessible(true);
                user = ctor.newInstance(userId);
            }
            Method createAsUser = systemCtx.getClass().getDeclaredMethod(
                    "createPackageContextAsUser", String.class, int.class, UserHandle.class
            );
            return (Context) createAsUser.invoke(systemCtx, pkg, Context.CONTEXT_IGNORE_SECURITY, user);
        } catch (Throwable t) {
            logError("createPackageContextAsUser failed for user " + userId, t);
            return systemCtx.createPackageContext(pkg, Context.CONTEXT_IGNORE_SECURITY);
        }
    }

    private static void sendConnect(IBinder binder, int uid) throws Exception {
        Parcel data = Parcel.obtain();
        try {
            data.writeInterfaceToken(DESCRIPTOR);
            data.writeInt(uid);
            binder.transact(1, data, null, IBinder.FLAG_ONEWAY);
        } finally {
            data.recycle();
        }
    }

    private static void sendStop(IBinder binder, ComponentName component, int uid) throws Exception {
        Parcel data = Parcel.obtain();
        try {
            data.writeInterfaceToken(DESCRIPTOR);
            data.writeInt(1);
            component.writeToParcel(data, 0);
            data.writeInt(uid);
            binder.transact(2, data, null, IBinder.FLAG_ONEWAY);
        } finally {
            data.recycle();
        }
    }

    private static void log(String msg) {
        Log.i(TAG, msg);
        appendLog("[rootmain] " + msg);
    }

    private static void logError(String msg, Throwable t) {
        Log.e(TAG, msg, t);
        StringWriter sw = new StringWriter();
        t.printStackTrace(new PrintWriter(sw));
        appendLog("[rootmain] " + msg + "\n" + sw);
    }

    private static void appendLog(String line) {
        try {
            try (FileWriter fw = new FileWriter(LOG_PATH, true)) {
                fw.write(line + "\n");
            }
        } catch (Throwable ignored) {
        }
    }

    @Override
    public Object call() {
        return new Object[]{Integer.valueOf(mUid), Boolean.valueOf(mIsDaemon)};
    }

    public static void main(String[] args) {
        System.out.close();
        System.err.close();
        if (args.length < 3) {
            System.exit(1);
        }
        Looper.prepareMainLooper();
        try {
            new RootServerMain(args);
        } catch (Throwable t) {
            logError("Error in RootServerMain", t);
            System.exit(1);
        }
        Looper.loop();
        System.exit(1);
    }

    private static final class ManagerContextWrapper extends ContextWrapper {
        private final ClassLoader mCl;
        private final Resources mRes;
        private final AssetManager mAssets;
        private final ApplicationInfo mAppInfo;

        ManagerContextWrapper(Context base, ClassLoader cl, Resources res, AssetManager assets, ApplicationInfo ai) {
            super(base);
            mCl = cl;
            mRes = res;
            mAssets = assets;
            mAppInfo = ai;
        }

        @Override
        public ClassLoader getClassLoader() {
            return mCl;
        }

        @Override
        public Resources getResources() {
            return mRes;
        }

        @Override
        public AssetManager getAssets() {
            return mAssets;
        }

        @Override
        public ApplicationInfo getApplicationInfo() {
            return mAppInfo;
        }

        @Override
        public String getPackageCodePath() {
            return mAppInfo.sourceDir;
        }

        @Override
        public String getPackageResourcePath() {
            return mAppInfo.publicSourceDir;
        }

        @Override
        public Context createDeviceProtectedStorageContext() {
            Context de = super.createDeviceProtectedStorageContext();
            if (de == null) return null;
            return new ManagerContextWrapper(de, mCl, mRes, mAssets, mAppInfo);
        }
    }
}
