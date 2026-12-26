#include <android/log.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <jni.h>
#include <sched.h>
#include <string>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
#include <vector>

#include "zygisk.hpp"

#define LOG_TAG "BakaSUParasite"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

static const char *kCfgPath = "/data/adb/bakasu_parasite/config.conf";
static constexpr const char *kMetaPath = "/data/adb/bakasu_parasite/manager.conf";
static constexpr const char *kApkPath = "/data/adb/bakasu_parasite/manager.apk";
static constexpr const char *kDexPath = "/data/adb/modules/bakasu_parasite/loader.dex";
static constexpr const char *kNativeSrcDir = "/data/adb/bakasu_parasite/native/arm64-v8a";
static constexpr const char *kLogPath = "/data/adb/bakasu_parasite/parasite.log";

static constexpr uint8_t kProtoVersion = 1;
static constexpr uint8_t kReplySkip = 0;
static constexpr uint8_t kReplyMatch = 1;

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

static bool send_two_fds(int sock, int fd1, int fd2) {
    uint8_t tag = 0x5A;
    struct iovec iov = { &tag, sizeof(tag) };
    char cmsg_buf[CMSG_SPACE(sizeof(int) * 2)] = {};
    struct msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cmsg_buf;
    msg.msg_controllen = sizeof(cmsg_buf);

    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int) * 2);
    int fds[2] = { fd1, fd2 };
    memcpy(CMSG_DATA(cmsg), fds, sizeof(fds));

    return sendmsg(sock, &msg, 0) == 1;
}

static bool recv_two_fds(int sock, int &fd1, int &fd2) {
    uint8_t tag = 0;
    struct iovec iov = { &tag, sizeof(tag) };
    char cmsg_buf[CMSG_SPACE(sizeof(int) * 2)] = {};
    struct msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cmsg_buf;
    msg.msg_controllen = sizeof(cmsg_buf);

    if (recvmsg(sock, &msg, 0) != 1 || tag != 0x5A) return false;
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    if (!cmsg || cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) return false;
    int fds[2] = { -1, -1 };
    memcpy(fds, CMSG_DATA(cmsg), sizeof(fds));
    fd1 = fds[0];
    fd2 = fds[1];
    return fd1 >= 0 && fd2 >= 0;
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

    // Ensure mountpoint dir exists inside host's code_cache directory.
    if (!data_dir.empty()) {
        std::string cc = data_dir + "/code_cache";
        std::string mp = cc + "/.bks_n";
        mkdir(cc.c_str(), 0771);
        mkdir(mp.c_str(), 0755);
    }

    uint8_t r = kReplyMatch;
    if (write_all(sock, &r, 1) &&
        send_str(sock, host_pkg) &&
        send_str(sock, manager_pkg) &&
        send_str(sock, app_class) &&
        send_str(sock, main_activity) &&
        send_two_fds(sock, apk_fd, dex_fd)) {
        std::string msg = "matched host=" + host_pkg + " manager=" + manager_pkg;
        companion_log(msg.c_str());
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
static std::string g_host_pkg;
static std::string g_manager_pkg;
static std::string g_app_class;
static std::string g_main_activity;
static std::string g_host_data_dir;
static std::string g_native_mount_dir;

static void (*orig_setArgV0)(JNIEnv *, jclass, jstring) = nullptr;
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

static void hook_setArgV0(JNIEnv *env, jclass clazz, jstring text) {
    if (orig_setArgV0) orig_setArgV0(env, clazz, text);
    if (g_matched && !g_installed) {
        g_armed = true;
        maybe_try_install(env);
    }
}

static jboolean hook_transactNative(JNIEnv *env, jobject thiz, jint code, jobject data, jobject reply, jint flags) {
    if (g_armed && !g_installed) {
        maybe_try_install(env);
    }
    return orig_transactNative ? orig_transactNative(env, thiz, code, data, reply, flags) : JNI_FALSE;
}

static bool ensure_private_mnt_ns() {
    struct stat self_ns = {}, init_ns = {};
    if (stat("/proc/self/ns/mnt", &self_ns) == 0 && stat("/proc/1/ns/mnt", &init_ns) == 0) {
        if (self_ns.st_ino == init_ns.st_ino) {
            if (unshare(CLONE_NEWNS) != 0) {
                LOGE("unshare(CLONE_NEWNS) failed: %s", strerror(errno));
                return false;
            }
            if (mount(nullptr, "/", nullptr, MS_REC | MS_SLAVE, nullptr) != 0) {
                LOGE("mount MS_SLAVE failed: %s", strerror(errno));
                return false;
            }
        }
    }
    return true;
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

        ok = recv_str(sock, g_host_pkg) &&
             recv_str(sock, g_manager_pkg) &&
             recv_str(sock, g_app_class) &&
             recv_str(sock, g_main_activity) &&
             recv_two_fds(sock, g_apk_fd, g_dex_fd);
        close(sock);
        if (!ok) {
            if (g_apk_fd >= 0) close(g_apk_fd);
            if (g_dex_fd >= 0) close(g_dex_fd);
            g_apk_fd = -1;
            g_dex_fd = -1;
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        g_host_data_dir = data_dir;
        g_matched = true;

        // Bind-mount native libs read-only inside the host's private mount namespace.
        if (!g_host_data_dir.empty() && ensure_private_mnt_ns()) {
            std::string mp = g_host_data_dir + "/code_cache/.bks_n";
            if (mount(kNativeSrcDir, mp.c_str(), nullptr, MS_BIND | MS_RDONLY, nullptr) == 0) {
                mount(nullptr, mp.c_str(), nullptr, MS_BIND | MS_REMOUNT | MS_RDONLY, nullptr);
                g_native_mount_dir = mp;
                LOGI("bind-mounted native libs to %s", mp.c_str());
            } else {
                LOGE("bind-mount native libs failed: %s", strerror(errno));
            }
        }

        JNINativeMethod proc_methods[] = {
            { "setArgV0", "(Ljava/lang/String;)V", reinterpret_cast<void *>(hook_setArgV0) },
        };
        api->hookJniNativeMethods(env, "android/os/Process", proc_methods, 1);
        if (proc_methods[0].fnPtr != reinterpret_cast<void *>(hook_setArgV0)) {
            *reinterpret_cast<void **>(&orig_setArgV0) = proc_methods[0].fnPtr;
        }

        JNINativeMethod bp_methods[] = {
            { "transactNative", "(ILandroid/os/Parcel;Landroid/os/Parcel;I)Z",
              reinterpret_cast<void *>(hook_transactNative) },
        };
        api->hookJniNativeMethods(env, "android/os/BinderProxy", bp_methods, 1);
        if (bp_methods[0].fnPtr != reinterpret_cast<void *>(hook_transactNative)) {
            *reinterpret_cast<void **>(&orig_transactNative) = bp_methods[0].fnPtr;
        }
    }

    void postAppSpecialize(const zygisk::AppSpecializeArgs *) override {
        if (!g_matched || g_dex_fd < 0 || g_apk_fd < 0) return;

        std::vector<uint8_t> dex_bytes;
        uint8_t chunk[16384];
        lseek(g_dex_fd, 0, SEEK_SET);
        ssize_t n;
        while ((n = read(g_dex_fd, chunk, sizeof(chunk))) > 0) {
            dex_bytes.insert(dex_bytes.end(), chunk, chunk + n);
        }
        close(g_dex_fd);
        g_dex_fd = -1;

        if (dex_bytes.empty()) {
            LOGE("loader.dex is empty");
            return;
        }

        // Keep backing buffer alive for InMemoryDexClassLoader lifetime in this single host process.
        uint8_t *pinned_dex = new uint8_t[dex_bytes.size()];
        memcpy(pinned_dex, dex_bytes.data(), dex_bytes.size());
        jobject dex_buf = env->NewDirectByteBuffer(pinned_dex, static_cast<jlong>(dex_bytes.size()));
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
        jstring loader_name = env->NewStringUTF("io.bakasu.parasite.ParasiticLoader");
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

        jstring j_native = env->NewStringUTF(g_native_mount_dir.c_str());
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
        g_apk_fd = -1; // Ownership transferred to Java ParcelFileDescriptor.adoptFd().
        if (env->ExceptionCheck()) {
            LOGE("ParasiticLoader.prepare threw exception");
            env->ExceptionClear();
        }
    }

private:
    zygisk::Api *api = nullptr;
    JNIEnv *env = nullptr;
};

REGISTER_ZYGISK_MODULE(ParasiteModule)
REGISTER_ZYGISK_COMPANION(companion_handler)
