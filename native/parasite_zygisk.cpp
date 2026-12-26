#include <android/log.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <jni.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "zygisk.hpp"

#define LOG_TAG "KernelSUParasite"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

static const char *kCfgPath = "/data/adb/kernelsu_parasite/config.conf";
static const char *kMetaPath = "/data/adb/kernelsu_parasite/manager.conf";
static const char *kApkPath = "/data/adb/kernelsu_parasite/manager.apk";
static const char *kDexPath = "/data/adb/modules/kernelsu_parasite/loader.dex";
static const char *kRootAssetsPath = "/data/adb/modules/kernelsu_parasite/root_assets.apk";
static const char *kNativeSrcDir = "/data/adb/kernelsu_parasite/native/arm64-v8a";
static const char *kLogPath = "/data/adb/kernelsu_parasite/parasite.log";
static const char *kApkSelinuxCtx = "u:object_r:apk_data_file:s0";

static constexpr uint8_t kProtoVersion = 2;
static constexpr uint8_t kReplySkip = 0;
static constexpr uint8_t kReplyMatch = 1;
static constexpr uint32_t kMaxDexSize = 4u * 1024u * 1024u;
static constexpr uint32_t kMaxApkSize = 160u * 1024u * 1024u;

static int create_memfd(const char *name) {
#ifdef __NR_memfd_create
    return static_cast<int>(syscall(__NR_memfd_create, name, MFD_CLOEXEC));
#else
    (void)name;
    errno = ENOSYS;
    return -1;
#endif
}

static void companion_log(const char *msg) {
    struct stat st = {};
    if (stat(kLogPath, &st) == 0 && st.st_size > 262144) {
        unlink(kLogPath);
    }
    int fd = open(kLogPath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) return;
    dprintf(fd, "[companion] %s\n", msg);
    close(fd);
}

static bool read_all(int fd, void *buf, size_t len) {
    uint8_t *p = static_cast<uint8_t *>(buf);
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

static bool write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = static_cast<const uint8_t *>(buf);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

static bool send_str(int fd, const std::string &s) {
    uint32_t n = static_cast<uint32_t>(s.size());
    if (!write_all(fd, &n, sizeof(n))) return false;
    return n == 0 || write_all(fd, s.data(), n);
}

static bool recv_str(int fd, std::string &out) {
    uint32_t n = 0;
    if (!read_all(fd, &n, sizeof(n))) return false;
    if (n > 4096) return false;
    out.assign(n, '\0');
    return n == 0 || read_all(fd, out.data(), n);
}

static bool send_file_bytes(int sock, int file_fd, uint32_t max_bytes) {
    struct stat st = {};
    if (fstat(file_fd, &st) != 0 || st.st_size <= 0 ||
        static_cast<uint64_t>(st.st_size) > max_bytes) {
        return false;
    }
    uint32_t total = static_cast<uint32_t>(st.st_size);
    if (!write_all(sock, &total, sizeof(total))) return false;
    uint8_t buf[65536];
    uint32_t sent = 0;
    while (sent < total) {
        uint32_t want = total - sent;
        if (want > sizeof(buf)) want = sizeof(buf);
        ssize_t n = read(file_fd, buf, want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        if (!write_all(sock, buf, static_cast<size_t>(n))) return false;
        sent += static_cast<uint32_t>(n);
    }
    return true;
}

static bool recv_file_to_memfd(int sock, const char *name, uint32_t max_bytes, int &out_fd, uint32_t &out_size) {
    uint32_t total = 0;
    if (!read_all(sock, &total, sizeof(total)) || total == 0 || total > max_bytes) return false;
    int mfd = create_memfd(name);
    if (mfd < 0) return false;
    uint8_t buf[65536];
    uint32_t got = 0;
    while (got < total) {
        uint32_t want = total - got;
        if (want > sizeof(buf)) want = sizeof(buf);
        if (!read_all(sock, buf, want)) {
            close(mfd);
            return false;
        }
        if (!write_all(mfd, buf, want)) {
            close(mfd);
            return false;
        }
        got += want;
    }
    lseek(mfd, 0, SEEK_SET);
    out_fd = mfd;
    out_size = total;
    return true;
}

static void copy_file_labeled(const char *src, const char *dst, mode_t mode) {
    struct stat sst = {}, dst_st = {};
    if (stat(src, &sst) != 0) return;
    if (stat(dst, &dst_st) == 0 && dst_st.st_size == sst.st_size &&
        dst_st.st_mtim.tv_sec >= sst.st_mtim.tv_sec) {
        chmod(dst, mode);
        setxattr(dst, "security.selinux", kApkSelinuxCtx, strlen(kApkSelinuxCtx) + 1, 0);
        return;
    }
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    std::string tmp = std::string(dst) + ".tmp";
    int out = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (out < 0) {
        close(in);
        return;
    }
    uint8_t buf[65536];
    ssize_t n;
    bool ok = true;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        if (!write_all(out, buf, static_cast<size_t>(n))) {
            ok = false;
            break;
        }
    }
    close(in);
    close(out);
    if (ok) {
        chmod(tmp.c_str(), mode);
        setxattr(tmp.c_str(), "security.selinux", kApkSelinuxCtx, strlen(kApkSelinuxCtx) + 1, 0);
        rename(tmp.c_str(), dst);
    } else {
        unlink(tmp.c_str());
    }
}

static bool stage_host_assets(const std::string &data_dir, std::string &out_native_dir) {
    if (data_dir.empty()) return false;
    std::string cc = data_dir + "/code_cache";
    std::string dir = cc + "/.bks_n";
    mkdir(cc.c_str(), 0771);
    mkdir(dir.c_str(), 0755);
    chmod(dir.c_str(), 0755);
    setxattr(dir.c_str(), "security.selinux", kApkSelinuxCtx, strlen(kApkSelinuxCtx) + 1, 0);

    // Stage native .so files (including libksud.so) with apk_data_file label.
    DIR *dp = opendir(kNativeSrcDir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != nullptr) {
            const char *name = de->d_name;
            size_t len = strlen(name);
            if (len < 4 || strcmp(name + len - 3, ".so") != 0) continue;
            std::string src = std::string(kNativeSrcDir) + "/" + name;
            std::string dst = dir + "/" + name;
            copy_file_labeled(src.c_str(), dst.c_str(), 0755);
        }
        closedir(dp);
    }

    // Stage read-only APK copy for AssetManager fallback if ApkAssets.loadFromFd rejects memfd.
    std::string apk_dst = dir + "/base.apk";
    copy_file_labeled(kApkPath, apk_dst.c_str(), 0444);

    // Stage tiny overlay zip providing parasite-aware assets/main.jar for libsu RootService.
    std::string root_assets_dst = dir + "/root_assets.apk";
    copy_file_labeled(kRootAssetsPath, root_assets_dst.c_str(), 0444);

    out_native_dir = dir;
    return true;
}

static std::string kv_get(const char *path, const char *key) {
    FILE *fp = fopen(path, "r");
    if (!fp) return "";
    char line[512];
    size_t klen = strlen(key);
    std::string val;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, key, klen) == 0 && line[klen] == '=') {
            val = line + klen + 1;
            while (!val.empty() && (val.back() == '\n' || val.back() == '\r')) {
                val.pop_back();
            }
            break;
        }
    }
    fclose(fp);
    return val;
}

static void companion_handler(int sock) {
    uint8_t ver = 0;
    std::string proc_name;
    std::string data_dir;
    if (!read_all(sock, &ver, 1) || ver != kProtoVersion ||
        !recv_str(sock, proc_name) || !recv_str(sock, data_dir)) {
        uint8_t r = kReplySkip;
        write_all(sock, &r, 1);
        return;
    }

    std::string enabled = kv_get(kCfgPath, "enabled");
    std::string host_pkg = kv_get(kCfgPath, "host_pkg");
    if (enabled != "1" || host_pkg.empty() || proc_name != host_pkg) {
        uint8_t r = kReplySkip;
        write_all(sock, &r, 1);
        return;
    }

    std::string manager_pkg = kv_get(kMetaPath, "manager_pkg");
    std::string app_class = kv_get(kMetaPath, "app_class");
    std::string main_activity = kv_get(kMetaPath, "main_activity");
    if (manager_pkg.empty() || main_activity.empty()) {
        companion_log("host matched but manager.conf incomplete");
        uint8_t r = kReplySkip;
        write_all(sock, &r, 1);
        return;
    }

    int apk_fd = open(kApkPath, O_RDONLY | O_CLOEXEC);
    int dex_fd = open(kDexPath, O_RDONLY | O_CLOEXEC);
    if (apk_fd < 0 || dex_fd < 0) {
        if (apk_fd >= 0) close(apk_fd);
        if (dex_fd >= 0) close(dex_fd);
        companion_log("failed to open manager.apk or loader.dex");
        uint8_t r = kReplySkip;
        write_all(sock, &r, 1);
        return;
    }

    std::string staged_dir;
    stage_host_assets(data_dir, staged_dir);

    uint8_t r = kReplyMatch;
    if (write_all(sock, &r, 1) &&
        send_str(sock, host_pkg) &&
        send_str(sock, manager_pkg) &&
        send_str(sock, app_class) &&
        send_str(sock, main_activity) &&
        send_str(sock, staged_dir) &&
        send_file_bytes(sock, apk_fd, kMaxApkSize) &&
        send_file_bytes(sock, dex_fd, kMaxDexSize)) {
        std::string msg = "matched host=" + host_pkg + " manager=" + manager_pkg + " stage=" + staged_dir;
        companion_log(msg.c_str());
        std::string ack;
        if (recv_str(sock, ack) && !ack.empty()) {
            companion_log(("ack: " + ack).c_str());
        } else {
            companion_log("ack: none");
        }
    } else {
        companion_log("failed streaming payload to host");
    }
    close(apk_fd);
    close(dex_fd);
}

// ---------- Target process state & JNI hooks ----------

static bool g_matched = false;
static volatile bool g_armed = false;
static volatile bool g_installed = false;
static JavaVM *g_jvm = nullptr;
static jclass g_loader_cls = nullptr;
static jmethodID g_try_install_mid = nullptr;

static int g_apk_fd = -1;
static int g_dex_fd = -1;
static uint32_t g_apk_size = 0;
static uint32_t g_dex_size = 0;
static std::string g_host_pkg;
static std::string g_manager_pkg;
static std::string g_app_class;
static std::string g_main_activity;
static std::string g_host_data_dir;
static std::string g_native_dir;

static jboolean (*orig_transactNative)(JNIEnv *, jobject, jint, jobject, jobject, jint) = nullptr;

static void maybe_try_install(JNIEnv *env) {
    if (!g_armed || g_installed || !g_loader_cls || !g_try_install_mid) return;
    if (env->ExceptionCheck()) return;
    jboolean ok = env->CallStaticBooleanMethod(g_loader_cls, g_try_install_mid);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return;
    }
    if (ok) {
        g_installed = true;
    }
}

static jboolean hook_transactNative(JNIEnv *env, jobject thiz, jint code, jobject data, jobject reply, jint flags) {
    if (g_armed && !g_installed) {
        maybe_try_install(env);
    }
    return orig_transactNative ? orig_transactNative(env, thiz, code, data, reply, flags) : JNI_FALSE;
}

static std::string jstr_to_std(JNIEnv *env, jstring s) {
    if (!s) return "";
    const char *c = env->GetStringUTFChars(s, nullptr);
    if (!c) return "";
    std::string out(c);
    env->ReleaseStringUTFChars(s, c);
    return out;
}

class ParasiteModule : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api *api, JNIEnv *env) override {
        this->api = api;
        this->env = env;
        env->GetJavaVM(&g_jvm);
    }

    void preAppSpecialize(zygisk::AppSpecializeArgs *args) override {
        if (!args) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        if (args->is_child_zygote && *args->is_child_zygote) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        uint32_t appid = static_cast<uint32_t>(args->uid) % 100000u;
        if (appid < 10000u || appid > 19999u) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        std::string proc_name = jstr_to_std(env, args->nice_name);
        if (proc_name.empty() || proc_name.find(':') != std::string::npos) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        std::string data_dir = jstr_to_std(env, args->app_data_dir);

        int sock = api->connectCompanion();
        if (sock < 0) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        uint8_t ver = kProtoVersion;
        uint8_t reply = kReplySkip;
        bool ok = write_all(sock, &ver, 1) &&
                  send_str(sock, proc_name) &&
                  send_str(sock, data_dir) &&
                  read_all(sock, &reply, 1) &&
                  reply == kReplyMatch;
        if (!ok) {
            close(sock);
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        bool s1 = recv_str(sock, g_host_pkg);
        bool s2 = s1 && recv_str(sock, g_manager_pkg);
        bool s3 = s2 && recv_str(sock, g_app_class);
        bool s4 = s3 && recv_str(sock, g_main_activity);
        bool s5 = s4 && recv_str(sock, g_native_dir);
        bool s6 = s5 && recv_file_to_memfd(sock, "bks_apk", kMaxApkSize, g_apk_fd, g_apk_size);
        bool s7 = s6 && recv_file_to_memfd(sock, "bks_dex", kMaxDexSize, g_dex_fd, g_dex_size);
        if (!s7) {
            char ack[160];
            snprintf(ack, sizeof(ack), "recv_fail s1..7=%d%d%d%d%d%d%d errno=%d",
                     s1, s2, s3, s4, s5, s6, s7, errno);
            send_str(sock, ack);
            close(sock);
            if (g_apk_fd >= 0) close(g_apk_fd);
            if (g_dex_fd >= 0) close(g_dex_fd);
            g_apk_fd = -1;
            g_dex_fd = -1;
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        g_host_data_dir = data_dir;
        g_matched = true;

        JNINativeMethod bp_methods[] = {
            { "transactNative", "(ILandroid/os/Parcel;Landroid/os/Parcel;I)Z",
              reinterpret_cast<void *>(hook_transactNative) },
        };
        api->hookJniNativeMethods(env, "android/os/BinderProxy", bp_methods, 1);
        if (bp_methods[0].fnPtr != reinterpret_cast<void *>(hook_transactNative)) {
            *reinterpret_cast<void **>(&orig_transactNative) = bp_methods[0].fnPtr;
        }

        char ack[256];
        snprintf(ack, sizeof(ack), "ok apk=%u dex=%u dir=%s bp=%p",
                 g_apk_size, g_dex_size, g_native_dir.c_str(),
                 reinterpret_cast<void *>(orig_transactNative));
        send_str(sock, ack);
        close(sock);
    }

    void postAppSpecialize(const zygisk::AppSpecializeArgs *) override {
        if (!g_matched || g_dex_fd < 0 || g_apk_fd < 0) return;

        lseek(g_dex_fd, 0, SEEK_SET);
        uint8_t *pinned_dex = new uint8_t[g_dex_size];
        if (!read_all(g_dex_fd, pinned_dex, g_dex_size)) {
            LOGE("failed to read loader.dex from memfd");
            delete[] pinned_dex;
            close(g_dex_fd);
            g_dex_fd = -1;
            return;
        }
        close(g_dex_fd);
        g_dex_fd = -1;

        jobject dex_buf = env->NewDirectByteBuffer(pinned_dex, static_cast<jlong>(g_dex_size));
        jclass cl_cls = env->FindClass("java/lang/ClassLoader");
        jmethodID get_sys_cl = env->GetStaticMethodID(cl_cls, "getSystemClassLoader", "()Ljava/lang/ClassLoader;");
        jobject sys_cl = env->CallStaticObjectMethod(cl_cls, get_sys_cl);

        jclass imcl_cls = env->FindClass("dalvik/system/InMemoryDexClassLoader");
        jmethodID imcl_ctor = env->GetMethodID(imcl_cls, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
        jobject loader_cl = env->NewObject(imcl_cls, imcl_ctor, dex_buf, sys_cl);
        if (env->ExceptionCheck() || !loader_cl) {
            LOGE("failed to construct InMemoryDexClassLoader for loader.dex");
            env->ExceptionClear();
            return;
        }

        jmethodID load_cls = env->GetMethodID(cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jstring loader_name = env->NewStringUTF("io.kernelsu.parasite.ParasiticLoader");
        jclass lcls = static_cast<jclass>(env->CallObjectMethod(loader_cl, load_cls, loader_name));
        if (env->ExceptionCheck() || !lcls) {
            LOGE("failed to load ParasiticLoader");
            env->ExceptionClear();
            return;
        }

        jmethodID prepare_mid = env->GetStaticMethodID(
                lcls,
                "prepare",
                "(ILjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"
        );
        g_try_install_mid = env->GetStaticMethodID(lcls, "tryInstall", "()Z");
        if (!prepare_mid || !g_try_install_mid) {
            LOGE("ParasiticLoader methods missing");
            env->ExceptionClear();
            return;
        }

        g_loader_cls = static_cast<jclass>(env->NewGlobalRef(lcls));

        jstring j_native = env->NewStringUTF(g_native_dir.c_str());
        jstring j_host = env->NewStringUTF(g_host_pkg.c_str());
        jstring j_mpkg = env->NewStringUTF(g_manager_pkg.c_str());
        jstring j_app = env->NewStringUTF(g_app_class.c_str());
        jstring j_act = env->NewStringUTF(g_main_activity.c_str());
        jstring j_data = env->NewStringUTF(g_host_data_dir.c_str());

        env->CallStaticVoidMethod(
                g_loader_cls, prepare_mid,
                static_cast<jint>(g_apk_fd),
                j_native, j_host, j_mpkg, j_app, j_act, j_data
        );
        g_apk_fd = -1;
        if (env->ExceptionCheck()) {
            LOGE("ParasiticLoader.prepare threw exception");
            env->ExceptionClear();
            return;
        }

        // Arm BinderProxy.transactNative hook immediately so install triggers as soon as
        // ActivityThread.mInstrumentation becomes non-null.
        g_armed = true;
        maybe_try_install(env);
    }

private:
    zygisk::Api *api = nullptr;
    JNIEnv *env = nullptr;
};

REGISTER_ZYGISK_MODULE(ParasiteModule)
REGISTER_ZYGISK_COMPANION(companion_handler)
