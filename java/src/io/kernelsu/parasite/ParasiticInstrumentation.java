package io.kernelsu.parasite;

import android.app.ActionBar;
import android.app.Activity;
import android.app.Application;
import android.app.Instrumentation;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.os.Bundle;
import android.os.PersistableBundle;
import android.view.Window;
import android.view.WindowManager;

import java.lang.reflect.Field;

public final class ParasiticInstrumentation extends Instrumentation {
    public static final String EXTRA_TARGET = "__bks_target";

    private final Instrumentation mBase;
    private final ParasiticLoader mLoader;

    public ParasiticInstrumentation(Instrumentation base, ParasiticLoader loader) {
        mBase = base;
        mLoader = loader;
    }

    private static Field findField(Class<?> cls, String name) {
        Class<?> cur = cls;
        while (cur != null) {
            try {
                Field f = cur.getDeclaredField(name);
                f.setAccessible(true);
                return f;
            } catch (NoSuchFieldException ignored) {
                cur = cur.getSuperclass();
            }
        }
        return null;
    }

    private void patchActivity(Activity activity) {
        if (activity == null) return;
        try {
            ParasiticContext pCtx = mLoader.createParasiticContext(activity.getBaseContext());
            if (pCtx != null) {
                Field fBase = findField(activity.getClass(), "mBase");
                if (fBase != null) fBase.set(activity, pCtx);

                Field fRes = findField(activity.getClass(), "mResources");
                if (fRes != null) fRes.set(activity, mLoader.getManagerResources());

                Field fTheme = findField(activity.getClass(), "mTheme");
                if (fTheme != null) fTheme.set(activity, null);

                Field fThemeRes = findField(activity.getClass(), "mThemeResource");
                if (fThemeRes != null) fThemeRes.setInt(activity, 0);
            }

            Application app = mLoader.getManagerApplication();
            if (app != null) {
                Field fApp = findField(activity.getClass(), "mApplication");
                if (fApp != null) fApp.set(activity, app);
            }

            String actName = activity.getClass().getName();
            boolean isWebUi = actName.endsWith("WebUIActivity") || actName.contains(".webui.");
            int managerTheme = mLoader.resolveManagerTheme(isWebUi);

            Field fInfo = findField(activity.getClass(), "mActivityInfo");
            if (fInfo != null) {
                ActivityInfo info = (ActivityInfo) fInfo.get(activity);
                if (info != null) {
                    // Use manager's NoActionBar theme (or 0 to avoid host theme ID collisions).
                    info.theme = managerTheme;
                    // Hosts like com.m4399.gamecenter disable hardware acceleration globally;
                    // Compose RuntimeShader / blur effects crash in ViewRootImpl.drawSoftware().
                    info.flags |= ActivityInfo.FLAG_HARDWARE_ACCELERATED;
                    if (info.applicationInfo != null) {
                        info.applicationInfo.flags |= android.content.pm.ApplicationInfo.FLAG_HARDWARE_ACCELERATED;
                    }
                }
            }
            if (managerTheme != 0) {
                activity.setTheme(managerTheme);
            }
            try {
                activity.requestWindowFeature(Window.FEATURE_NO_TITLE);
            } catch (Throwable ignored) {
            }
            try {
                Window w = activity.getWindow();
                if (w != null) {
                    w.setFlags(
                            WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED,
                            WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED
                    );
                }
            } catch (Throwable ignored) {
            }
        } catch (Throwable t) {
            mLoader.logError("patchActivity failed", t);
        }
    }

    private void hideActionBar(Activity activity) {
        try {
            ActionBar ab = activity.getActionBar();
            if (ab != null) ab.hide();
        } catch (Throwable ignored) {
        }
    }

    @Override
    public Application newApplication(ClassLoader cl, String className, Context context)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        Application app = mLoader.createManagerApplication(context);
        if (app != null) {
            return app;
        }
        return super.newApplication(cl, className, context);
    }

    @Override
    public void callApplicationOnCreate(Application app) {
        if (mLoader.isManagerObject(app)) {
            mLoader.clearHostProviders();
        }
        try {
            if (mBase != null) {
                mBase.callApplicationOnCreate(app);
            } else {
                super.callApplicationOnCreate(app);
            }
        } catch (Throwable t) {
            mLoader.logError("callApplicationOnCreate failed", t);
        }
    }

    @Override
    public Activity newActivity(ClassLoader cl, String className, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        String target = null;
        if (intent != null) {
            target = intent.getStringExtra(EXTRA_TARGET);
        }
        if (target == null || target.isEmpty()) {
            target = mLoader.getMainActivityClass();
        }
        try {
            ClassLoader mcl = mLoader.getManagerClassLoader();
            if (mcl != null && target != null && !target.isEmpty()) {
                mLoader.log("newActivity target=" + target + " (host=" + className + ")");
                return (Activity) mcl.loadClass(target).getDeclaredConstructor().newInstance();
            }
        } catch (Throwable t) {
            mLoader.logError("newActivity failed for " + target, t);
        }
        return super.newActivity(cl, className, intent);
    }

    @Override
    public void callActivityOnCreate(Activity activity, Bundle icicle) {
        if (mLoader.isManagerObject(activity)) {
            mLoader.ensureManagerApplication(activity.getBaseContext());
            patchActivity(activity);
        }
        try {
            if (mBase != null) {
                mBase.callActivityOnCreate(activity, icicle);
            } else {
                super.callActivityOnCreate(activity, icicle);
            }
            if (mLoader.isManagerObject(activity)) {
                hideActionBar(activity);
            }
        } catch (Throwable t) {
            mLoader.logError("callActivityOnCreate failed", t);
            throw t;
        }
    }

    @Override
    public void callActivityOnCreate(Activity activity, Bundle icicle, PersistableBundle persistentState) {
        if (mLoader.isManagerObject(activity)) {
            mLoader.ensureManagerApplication(activity.getBaseContext());
            patchActivity(activity);
        }
        try {
            if (mBase != null) {
                mBase.callActivityOnCreate(activity, icicle, persistentState);
            } else {
                super.callActivityOnCreate(activity, icicle, persistentState);
            }
            if (mLoader.isManagerObject(activity)) {
                hideActionBar(activity);
            }
        } catch (Throwable t) {
            mLoader.logError("callActivityOnCreate(persistable) failed", t);
            throw t;
        }
    }

    @Override
    public void callActivityOnStart(Activity activity) {
        if (mBase != null) mBase.callActivityOnStart(activity);
        else super.callActivityOnStart(activity);
    }

    @Override
    public void callActivityOnResume(Activity activity) {
        if (mBase != null) mBase.callActivityOnResume(activity);
        else super.callActivityOnResume(activity);
    }

    @Override
    public void callActivityOnPause(Activity activity) {
        if (mBase != null) mBase.callActivityOnPause(activity);
        else super.callActivityOnPause(activity);
    }

    @Override
    public void callActivityOnStop(Activity activity) {
        if (mBase != null) mBase.callActivityOnStop(activity);
        else super.callActivityOnStop(activity);
    }

    @Override
    public void callActivityOnDestroy(Activity activity) {
        if (mBase != null) mBase.callActivityOnDestroy(activity);
        else super.callActivityOnDestroy(activity);
    }
}
