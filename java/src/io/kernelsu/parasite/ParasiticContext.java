package io.kernelsu.parasite;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.pm.ApplicationInfo;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.view.Display;
import android.view.LayoutInflater;

public final class ParasiticContext extends ContextWrapper {
    private final Resources mResources;
    private final AssetManager mAssets;
    private final ClassLoader mClassLoader;
    private final ApplicationInfo mAppInfo;
    private Resources.Theme mTheme;
    private LayoutInflater mInflater;

    public ParasiticContext(
            Context base,
            Resources resources,
            AssetManager assets,
            ClassLoader classLoader,
            ApplicationInfo appInfo
    ) {
        super(base);
        mResources = resources;
        mAssets = assets;
        mClassLoader = classLoader;
        mAppInfo = appInfo;
    }

    @Override
    public Resources getResources() {
        return mResources;
    }

    @Override
    public AssetManager getAssets() {
        return mAssets;
    }

    @Override
    public ClassLoader getClassLoader() {
        return mClassLoader;
    }

    @Override
    public ApplicationInfo getApplicationInfo() {
        return mAppInfo;
    }

    @Override
    public String getPackageCodePath() {
        if (mAppInfo != null && mAppInfo.sourceDir != null && !mAppInfo.sourceDir.isEmpty()) {
            return mAppInfo.sourceDir;
        }
        return super.getPackageCodePath();
    }

    @Override
    public String getPackageResourcePath() {
        if (mAppInfo != null && mAppInfo.publicSourceDir != null && !mAppInfo.publicSourceDir.isEmpty()) {
            return mAppInfo.publicSourceDir;
        }
        return super.getPackageResourcePath();
    }

    @Override
    public synchronized Resources.Theme getTheme() {
        if (mTheme == null) {
            mTheme = mResources.newTheme();
            Resources.Theme baseTheme = getBaseContext().getTheme();
            if (baseTheme != null) {
                mTheme.setTo(baseTheme);
            }
        }
        return mTheme;
    }

    @Override
    public void setTheme(int resid) {
        getTheme().applyStyle(resid, true);
    }

    @Override
    public Object getSystemService(String name) {
        if (LAYOUT_INFLATER_SERVICE.equals(name)) {
            if (mInflater == null) {
                LayoutInflater base = LayoutInflater.from(getBaseContext());
                mInflater = base.cloneInContext(this);
            }
            return mInflater;
        }
        return super.getSystemService(name);
    }

    @Override
    public Context createConfigurationContext(Configuration overrideConfiguration) {
        Context cfgCtx = super.createConfigurationContext(overrideConfiguration);
        Configuration merged = new Configuration(mResources.getConfiguration());
        merged.updateFrom(overrideConfiguration);
        Resources res = new Resources(mAssets, mResources.getDisplayMetrics(), merged);
        return new ParasiticContext(cfgCtx, res, mAssets, mClassLoader, mAppInfo);
    }

    @Override
    public Context createDisplayContext(Display display) {
        Context dispCtx = super.createDisplayContext(display);
        return new ParasiticContext(dispCtx, mResources, mAssets, mClassLoader, mAppInfo);
    }

    @Override
    public Context createDeviceProtectedStorageContext() {
        Context deCtx = super.createDeviceProtectedStorageContext();
        if (deCtx == null) return null;
        return new ParasiticContext(deCtx, mResources, mAssets, mClassLoader, mAppInfo);
    }
}
