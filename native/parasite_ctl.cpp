#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/ioctl.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <vector>

// Matches KernelSU uapi/supercall.h
static constexpr uint32_t KSU_INSTALL_MAGIC1 = 0xDEADBEEF;
static constexpr uint32_t KSU_INSTALL_MAGIC2 = 0xCAFEBABE;

static constexpr uint8_t DYNAMIC_MANAGER_OP_GET = 1;
static constexpr uint8_t DYNAMIC_MANAGER_OP_WIPE = 2;
static constexpr uint8_t DYNAMIC_MANAGER_OP_SET_SYNCHRONOUS = 3;

static constexpr uint32_t CERT_MIN_LENGTH = 0x100;  // dynamic_manager.c:61
static constexpr uint32_t CERT_MAX_LENGTH = 1024;   // apk_sign.c:139

static constexpr const char *kDmOwnedPath = "/data/adb/kernelsu_parasite/dm_owned";
static constexpr const char *kKoUidPath = "/sys/module/kernelsu_parasite/parameters/uid";
static constexpr const char *kKoStatusPath = "/sys/module/kernelsu_parasite/parameters/status";

struct ksu_dynamic_manager_cmd {
    uint8_t operation;
    unsigned int size;
    uint8_t hash[64];
};

struct ksu_get_info_cmd {
    uint32_t version;
    uint32_t flags;
    uint32_t features;
    uint32_t uapi_version;
};

#define KSU_IOCTL_GET_INFO _IOR('K', 2, struct ksu_get_info_cmd)
#define KSU_IOCTL_DYNAMIC_MANAGER _IOC(_IOC_READ | _IOC_WRITE, 'K', 103, 0)

static int open_ksu_fd() {
    int fd = -1;
    syscall(SYS_reboot, KSU_INSTALL_MAGIC1, KSU_INSTALL_MAGIC2, 0, &fd);
    return fd;
}

static uint16_t read_u16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static uint32_t read_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

static std::string json_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            char buf[8];
            snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

// ---------- Minimal FIPS 180-4 SHA-256 ----------

static inline uint32_t rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32 - n));
}

static std::string sha256_hex(const uint8_t *data, size_t len) {
    static const uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };

    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    std::vector<uint8_t> msg(data, data + len);
    uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFF));

    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(msg[off + i * 4]) << 24) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(msg[off + i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    char hex[65];
    for (int i = 0; i < 8; ++i) snprintf(hex + i * 8, 9, "%08x", h[i]);
    hex[64] = '\0';
    return std::string(hex);
}

// ---------- KMI Detection (matches userspace/ksud/src/boot_patch.rs) ----------

static std::string detect_kmi_from_string(const std::string &ver) {
    // Match (\d+\.\d+)(?:\S+)?(android\d+)(?:-(\d+))?
    size_t a_pos = ver.find("android");
    if (a_pos == std::string::npos) return "";
    size_t ad_start = a_pos + 7;
    size_t ad_end = ad_start;
    while (ad_end < ver.size() && ver[ad_end] >= '0' && ver[ad_end] <= '9') ad_end++;
    if (ad_end == ad_start) return "";
    std::string android_ver = ver.substr(a_pos, ad_end - a_pos);

    int gen = -1;
    if (ad_end + 1 < ver.size() && ver[ad_end] == '-' && ver[ad_end + 1] >= '0' && ver[ad_end + 1] <= '9') {
        size_t g_end = ad_end + 1;
        while (g_end < ver.size() && ver[g_end] >= '0' && ver[g_end] <= '9') g_end++;
        gen = atoi(ver.substr(ad_end + 1, g_end - (ad_end + 1)).c_str());
    }

    std::string kver;
    for (size_t i = 0; i < a_pos; ++i) {
        if (ver[i] >= '0' && ver[i] <= '9') {
            size_t j = i;
            while (j < a_pos && ver[j] >= '0' && ver[j] <= '9') j++;
            if (j < a_pos && ver[j] == '.' && j + 1 < a_pos && ver[j + 1] >= '0' && ver[j + 1] <= '9') {
                size_t k = j + 1;
                while (k < a_pos && ver[k] >= '0' && ver[k] <= '9') k++;
                kver = ver.substr(i, k - i);
                break;
            }
            i = j;
        }
    }
    if (kver.empty()) return "";

    std::string kmi = android_ver + "-" + kver;
    if (kmi == "android17-6.18") {
        if (gen >= 6 || gen < 0) return "android17-6.18-kg6";
        return "android17-6.18-kg5";
    }
    return kmi;
}

static std::string detect_kmi() {
    struct utsname uts = {};
    if (uname(&uts) != 0) return "";
    return detect_kmi_from_string(uts.release);
}

static bool is_ko_loaded() {
    FILE *fp = fopen("/proc/modules", "r");
    if (!fp) return false;
    char line[256];
    bool found = false;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "kernelsu_parasite ", 18) == 0) {
            found = true;
            break;
        }
    }
    fclose(fp);
    return found;
}

static bool read_text_file(const char *path, std::string &out) {
    FILE *fp = fopen(path, "r");
    if (!fp) return false;
    char buf[512];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    out.assign(buf, n);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return true;
}

static int write_text_file(const char *path, const std::string &val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    ssize_t n = write(fd, val.data(), val.size());
    int err = (n == static_cast<ssize_t>(val.size())) ? 0 : errno;
    close(fd);
    return err;
}

// ---------- APK v2 Signature Inspector (matches kernel/manager/apk_sign.c) ----------

struct ApkSignResult {
    bool ok = false;
    bool compatible = false;
    uint32_t size = 0;
    std::string hash;
    bool has_v1 = false;
    int v2_blocks = 0;
    bool unexpected_block = false;
    uint32_t unexpected_id = 0;
    std::string error;
};

static bool pread_exact(int fd, void *buf, size_t len, uint64_t off, uint64_t limit) {
    if (off > limit || len > static_cast<size_t>(limit - off)) return false;
    uint8_t *p = static_cast<uint8_t *>(buf);
    size_t got = 0;
    while (got < len) {
        ssize_t n = pread(fd, p + got, len - got, static_cast<off_t>(off + got));
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

static bool read_lp_end(int fd, uint64_t &pos, uint64_t container_end, uint64_t &val_end) {
    uint8_t b[4];
    if (!pread_exact(fd, b, 4, pos, container_end)) return false;
    uint32_t len = read_u32(b);
    pos += 4;
    if (len > container_end - pos) return false;
    val_end = pos + len;
    return true;
}

struct ZipLocalHeader {
    uint32_t sig;
    uint16_t ver;
    uint16_t flags;
    uint16_t method;
    uint16_t mod_time;
    uint16_t mod_date;
    uint32_t crc32;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint16_t name_len;
    uint16_t extra_len;
} __attribute__((packed));

static bool apk_has_v1_manifest(int fd, uint64_t file_size) {
    static const char kManifest[] = "META-INF/MANIFEST.MF";
    constexpr size_t kManifestLen = sizeof(kManifest) - 1;
    uint64_t pos = 0;
    ZipLocalHeader hdr = {};
    while (pread_exact(fd, &hdr, sizeof(hdr), pos, file_size)) {
        if (hdr.sig != 0x04034b50u) return false;
        pos += sizeof(hdr);
        if (hdr.name_len == kManifestLen) {
            char name[kManifestLen];
            if (!pread_exact(fd, name, kManifestLen, pos, file_size)) return false;
            if (memcmp(name, kManifest, kManifestLen) == 0) return true;
        }
        if (hdr.name_len > file_size - pos) return false;
        pos += hdr.name_len;
        if (hdr.extra_len > file_size - pos) return false;
        pos += hdr.extra_len;
        if (hdr.comp_size > file_size - pos) return false;
        pos += hdr.comp_size;
    }
    return false;
}

static ApkSignResult inspect_apk_v2_sign(const char *path) {
    ApkSignResult res;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        res.error = "open_failed";
        return res;
    }
    struct stat st = {};
    if (fstat(fd, &st) != 0 || st.st_size < 22) {
        close(fd);
        res.error = "stat_failed";
        return res;
    }
    uint64_t file_size = static_cast<uint64_t>(st.st_size);

    uint64_t eocd_pos = 0;
    bool found_eocd = false;
    uint64_t max_scan = file_size < 0x10016ULL ? file_size - 22 : 0xFFFFULL;
    for (uint64_t i = 0; i <= max_scan; ++i) {
        uint8_t cb[2];
        if (!pread_exact(fd, cb, 2, file_size - i - 2, file_size)) break;
        uint16_t comment_len = read_u16(cb);
        if (comment_len == i && file_size >= i + 22) {
            uint64_t cand = file_size - i - 22;
            uint8_t mb[4];
            if (pread_exact(fd, mb, 4, cand, file_size) && read_u32(mb) == 0x06054b50u) {
                eocd_pos = cand;
                found_eocd = true;
                break;
            }
        }
    }
    if (!found_eocd) {
        close(fd);
        res.error = "no_eocd";
        return res;
    }

    uint8_t cdb[4];
    if (!pread_exact(fd, cdb, 4, eocd_pos + 16, file_size)) {
        close(fd);
        res.error = "bad_cd_offset";
        return res;
    }
    uint32_t cd_offset = read_u32(cdb);
    if (cd_offset < 0x20 || cd_offset > file_size) {
        close(fd);
        res.error = "bad_cd_offset";
        return res;
    }

    uint64_t pairs_end = static_cast<uint64_t>(cd_offset) - 0x18ULL;
    uint8_t footer[24];
    if (!pread_exact(fd, footer, 24, pairs_end, cd_offset)) {
        close(fd);
        res.error = "no_sig_block";
        return res;
    }
    uint64_t block_size = static_cast<uint64_t>(read_u32(footer)) |
                          (static_cast<uint64_t>(read_u32(footer + 4)) << 32);
    if (memcmp(footer + 8, "APK Sig Block 42", 16) != 0) {
        close(fd);
        res.error = "no_v2_sig_block";
        return res;
    }
    if (block_size < 0x18ULL || block_size > static_cast<uint64_t>(cd_offset) - 8ULL) {
        close(fd);
        res.error = "bad_block_size";
        return res;
    }
    uint64_t pos = static_cast<uint64_t>(cd_offset) - block_size - 8ULL;
    uint8_t head[8];
    if (!pread_exact(fd, head, 8, pos, pairs_end)) {
        close(fd);
        res.error = "bad_block_head";
        return res;
    }
    uint64_t head_size = static_cast<uint64_t>(read_u32(head)) |
                         (static_cast<uint64_t>(read_u32(head + 4)) << 32);
    if (head_size != block_size) {
        close(fd);
        res.error = "block_size_mismatch";
        return res;
    }
    pos += 8;

    while (pos < pairs_end) {
        uint8_t lenb[8];
        if (!pread_exact(fd, lenb, 8, pos, pairs_end)) break;
        pos += 8;
        uint64_t pair_len = static_cast<uint64_t>(read_u32(lenb)) |
                            (static_cast<uint64_t>(read_u32(lenb + 4)) << 32);
        if (pair_len < 4 || pair_len > pairs_end - pos) break;
        uint64_t pair_end = pos + pair_len;
        uint8_t idb[4];
        if (!pread_exact(fd, idb, 4, pos, pair_end)) break;
        uint32_t id = read_u32(idb);
        pos += 4;

        if (id == 0x7109871au) {
            res.v2_blocks++;
            uint64_t signers_end = 0, signer_end = 0, sd_end = 0, dig_end = 0, certs_end = 0;
            if (read_lp_end(fd, pos, pair_end, signers_end) &&
                read_lp_end(fd, pos, signers_end, signer_end) &&
                read_lp_end(fd, pos, signer_end, sd_end) &&
                read_lp_end(fd, pos, sd_end, dig_end)) {
                pos = dig_end;
                uint8_t csb[4];
                if (read_lp_end(fd, pos, sd_end, certs_end) &&
                    pread_exact(fd, csb, 4, pos, certs_end)) {
                    pos += 4;
                    uint32_t csz = read_u32(csb);
                    if (csz <= certs_end - pos && csz <= 65536) {
                        std::vector<uint8_t> cert(csz);
                        if (pread_exact(fd, cert.data(), csz, pos, certs_end)) {
                            res.ok = true;
                            res.size = csz;
                            res.hash = sha256_hex(cert.data(), csz);
                        }
                    }
                }
            }
        } else if (id != 0x42726577u) {
            // apk_sign.c:328 rejects any unknown block ID (including v3 0xf05368c0)
            res.unexpected_block = true;
            res.unexpected_id = id;
        }
        pos = pair_end;
    }

    res.has_v1 = apk_has_v1_manifest(fd, file_size);
    close(fd);

    if (!res.ok) {
        if (res.error.empty()) res.error = "no_v2_cert";
        return res;
    }

    res.compatible = (res.v2_blocks == 1) &&
                     (!res.unexpected_block) &&
                     (!res.has_v1) &&
                     (res.size >= CERT_MIN_LENGTH) &&
                     (res.size <= CERT_MAX_LENGTH);
    if (!res.compatible) {
        if (res.size < CERT_MIN_LENGTH || res.size > CERT_MAX_LENGTH) res.error = "cert_size_out_of_range";
        else if (res.has_v1) res.error = "has_v1_signature";
        else if (res.unexpected_block) res.error = "unexpected_sig_block";
        else if (res.v2_blocks != 1) res.error = "bad_v2_block_count";
    }
    return res;
}

static bool write_dm_owned(bool owned) {
    if (!owned) {
        unlink(kDmOwnedPath);
        return true;
    }
    int fd = open(kDmOwnedPath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    ssize_t n = write(fd, "1\n", 2);
    close(fd);
    return n == 2;
}

static bool is_dm_owned() {
    struct stat st = {};
    return stat(kDmOwnedPath, &st) == 0;
}

// ---------- AXML Manifest Parser ----------

static bool is_safe_ident(const std::string &s) {
    if (s.empty() || s.size() > 256) return false;
    for (unsigned char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '$')) {
            return false;
        }
    }
    return true;
}

static std::string resolve_class(const std::string &pkg, const std::string &name) {
    if (name.empty()) return "";
    if (name[0] == '.') return pkg + name;
    if (name.find('.') == std::string::npos) return pkg + "." + name;
    return name;
}

static std::string decode_pool_utf8(const uint8_t *data, size_t len, size_t off) {
    if (off >= len) return "";
    size_t pos = off;
    if (data[pos] & 0x80) pos += 2; else pos += 1;
    if (pos >= len) return "";
    size_t byte_len = 0;
    if (data[pos] & 0x80) {
        if (pos + 1 >= len) return "";
        byte_len = ((static_cast<size_t>(data[pos] & 0x7F)) << 8) | data[pos + 1];
        pos += 2;
    } else {
        byte_len = data[pos];
        pos += 1;
    }
    if (pos + byte_len > len) return "";
    return std::string(reinterpret_cast<const char *>(data + pos), byte_len);
}

static std::string decode_pool_utf16(const uint8_t *data, size_t len, size_t off) {
    if (off + 2 > len) return "";
    size_t pos = off;
    size_t ch_len = read_u16(data + pos);
    pos += 2;
    if (ch_len & 0x8000) {
        if (pos + 2 > len) return "";
        ch_len = ((ch_len & 0x7FFF) << 16) | read_u16(data + pos);
        pos += 2;
    }
    if (ch_len > 65536 || pos + ch_len * 2 > len) return "";
    std::string out;
    out.reserve(ch_len);
    for (size_t i = 0; i < ch_len; ++i) {
        uint16_t u = read_u16(data + pos + i * 2);
        if (u == 0) break;
        if (u < 0x80) out.push_back(static_cast<char>(u));
        else if (u < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (u >> 6)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (u >> 12)));
            out.push_back(static_cast<char>(0x80 | ((u >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        }
    }
    return out;
}

static int cmd_parse_axml() {
    std::vector<uint8_t> buf;
    uint8_t chunk[16384];
    ssize_t n;
    while ((n = read(STDIN_FILENO, chunk, sizeof(chunk))) > 0) {
        if (buf.size() + static_cast<size_t>(n) > 8 * 1024 * 1024) {
            fprintf(stderr, "manifest too large\n");
            return 1;
        }
        buf.insert(buf.end(), chunk, chunk + n);
    }
    if (buf.size() < 8 || read_u16(buf.data()) != 0x0003) {
        fprintf(stderr, "invalid binary xml\n");
        return 1;
    }

    std::vector<std::string> strings;
    auto get_str = [&](uint32_t idx) -> std::string {
        if (idx == 0xFFFFFFFFu || idx >= strings.size()) return "";
        return strings[idx];
    };

    std::string pkg_name, app_class, main_activity, cur_activity, fallback_activity;
    bool cur_activity_enabled = true;
    bool in_activity = false, in_intent_filter = false;
    bool has_main = false, has_launcher = false;
    int depth = 0, activity_depth = -1, filter_depth = -1;

    size_t pos = read_u16(buf.data() + 2);
    if (pos < 8) pos = 8;

    while (pos + 8 <= buf.size()) {
        uint16_t type = read_u16(buf.data() + pos);
        uint16_t hdr_size = read_u16(buf.data() + pos + 2);
        uint32_t chunk_size = read_u32(buf.data() + pos + 4);
        if (chunk_size < 8 || hdr_size < 8 || pos + chunk_size > buf.size()) break;

        if (type == 0x0001 && pos + 28 <= buf.size()) {
            uint32_t str_count = read_u32(buf.data() + pos + 8);
            uint32_t flags = read_u32(buf.data() + pos + 16);
            uint32_t strings_start = read_u32(buf.data() + pos + 20);
            bool is_utf8 = (flags & (1u << 8)) != 0;
            size_t offsets_base = pos + hdr_size;
            size_t pool_base = pos + strings_start;
            if (offsets_base + static_cast<size_t>(str_count) * 4 <= pos + chunk_size &&
                pool_base <= pos + chunk_size) {
                strings.reserve(str_count);
                for (uint32_t i = 0; i < str_count; ++i) {
                    uint32_t off = read_u32(buf.data() + offsets_base + i * 4);
                    if (pool_base + off >= pos + chunk_size) strings.emplace_back("");
                    else if (is_utf8) strings.push_back(decode_pool_utf8(buf.data() + pool_base, pos + chunk_size - pool_base, off));
                    else strings.push_back(decode_pool_utf16(buf.data() + pool_base, pos + chunk_size - pool_base, off));
                }
            }
        } else if (type == 0x0102 && pos + hdr_size + 20 <= pos + chunk_size) {
            depth++;
            size_t ext = pos + hdr_size;
            uint32_t elem_name_idx = read_u32(buf.data() + ext + 4);
            uint16_t attr_start = read_u16(buf.data() + ext + 8);
            uint16_t attr_size = read_u16(buf.data() + ext + 10);
            uint16_t attr_count = read_u16(buf.data() + ext + 12);
            std::string elem = get_str(elem_name_idx);
            std::string attr_pkg, attr_name;
            bool attr_enabled = true;

            if (attr_size >= 20) {
                size_t a_base = ext + attr_start;
                for (uint16_t i = 0; i < attr_count; ++i) {
                    size_t ap = a_base + static_cast<size_t>(i) * attr_size;
                    if (ap + 20 > pos + chunk_size) break;
                    std::string aname = get_str(read_u32(buf.data() + ap + 4));
                    uint32_t raw_idx = read_u32(buf.data() + ap + 8);
                    uint8_t val_type = buf[ap + 15];
                    uint32_t val_data = read_u32(buf.data() + ap + 16);
                    std::string aval = (raw_idx != 0xFFFFFFFFu) ? get_str(raw_idx) :
                                       (val_type == 0x03 ? get_str(val_data) : "");
                    if (aname == "package" && elem == "manifest") attr_pkg = aval;
                    else if (aname == "name") attr_name = aval;
                    else if (aname == "enabled" && val_type == 0x12) attr_enabled = (val_data != 0);
                }
            }

            if (elem == "manifest" && pkg_name.empty()) pkg_name = attr_pkg;
            else if (elem == "application" && app_class.empty() && !attr_name.empty()) app_class = resolve_class(pkg_name, attr_name);
            else if (elem == "activity" && !attr_name.empty()) {
                in_activity = true;
                activity_depth = depth;
                cur_activity = resolve_class(pkg_name, attr_name);
                cur_activity_enabled = attr_enabled;
                if (fallback_activity.empty() && attr_enabled) fallback_activity = cur_activity;
            } else if (elem == "intent-filter" && in_activity) {
                in_intent_filter = true;
                filter_depth = depth;
                has_main = false;
                has_launcher = false;
            } else if (elem == "action" && in_intent_filter && attr_name == "android.intent.action.MAIN") {
                has_main = true;
            } else if (elem == "category" && in_intent_filter && attr_name == "android.intent.category.LAUNCHER") {
                has_launcher = true;
            }
        } else if (type == 0x0103) {
            if (in_intent_filter && depth == filter_depth) {
                if (has_main && has_launcher && cur_activity_enabled && main_activity.empty()) main_activity = cur_activity;
                in_intent_filter = false;
                filter_depth = -1;
            }
            if (in_activity && depth == activity_depth) {
                in_activity = false;
                activity_depth = -1;
                cur_activity.clear();
            }
            if (depth > 0) depth--;
        }
        pos += chunk_size;
    }

    if (main_activity.empty()) main_activity = fallback_activity;
    if (!is_safe_ident(pkg_name) || !is_safe_ident(main_activity)) {
        fprintf(stderr, "failed to parse valid package/main_activity (pkg=%s main=%s)\n",
                pkg_name.c_str(), main_activity.c_str());
        return 1;
    }
    if (!app_class.empty() && !is_safe_ident(app_class)) {
        fprintf(stderr, "invalid app_class: %s\n", app_class.c_str());
        return 1;
    }
    printf("manager_pkg=%s\napp_class=%s\nmain_activity=%s\n",
           pkg_name.c_str(), app_class.c_str(), main_activity.c_str());
    return 0;
}

// ---------- CLI commands ----------

static int cmd_set(const char *uid_str) {
    char *end = nullptr;
    unsigned long uid = strtoul(uid_str, &end, 10);
    if (!uid_str[0] || !end || *end != '\0') {
        fprintf(stderr, "invalid uid: %s\n", uid_str);
        return 1;
    }
    unsigned long appid = uid % 100000UL;
    if (appid < 10000UL || appid > 19999UL) {
        fprintf(stderr, "refusing non-application uid=%lu (appid=%lu)\n", uid, appid);
        return 1;
    }
    int err = write_text_file(kKoUidPath, std::to_string(uid) + "\n");
    if (err != 0) {
        fprintf(stderr, "failed to write %s: %s (%d)\n", kKoUidPath, strerror(err), err);
        return 3;
    }
    printf("ok uid=%lu\n", uid);
    return 0;
}

static int cmd_get() {
    std::string val;
    if (!read_text_file(kKoUidPath, val)) {
        fprintf(stderr, "kernelsu_parasite.ko not loaded\n");
        return 3;
    }
    printf("%s\n", val.c_str());
    return 0;
}

static int cmd_clear() {
    int err = write_text_file(kKoUidPath, "0\n");
    if (err != 0) {
        fprintf(stderr, "failed to clear %s: %s (%d)\n", kKoUidPath, strerror(err), err);
        return 3;
    }
    printf("ok cleared\n");
    return 0;
}

static int cmd_apk_sign(const char *apk_path) {
    ApkSignResult r = inspect_apk_v2_sign(apk_path);
    char hex_sz[16];
    snprintf(hex_sz, sizeof(hex_sz), "0x%04x", r.size);
    char unexp_hex[16];
    snprintf(unexp_hex, sizeof(unexp_hex), "0x%08x", r.unexpected_id);
    printf("{\"ok\":%s,\"compatible\":%s,\"size\":%u,\"size_hex\":\"%s\",\"hash\":\"%s\","
           "\"has_v1\":%s,\"v2_blocks\":%d,\"unexpected_block\":%s,\"unexpected_id\":\"%s\",\"error\":\"%s\"}\n",
           r.ok ? "true" : "false",
           r.compatible ? "true" : "false",
           r.size, hex_sz, r.hash.c_str(),
           r.has_v1 ? "true" : "false",
           r.v2_blocks,
           r.unexpected_block ? "true" : "false",
           r.unexpected_block ? unexp_hex : "",
           json_escape(r.error).c_str());
    return 0;
}

static int cmd_dm_check(const char *target_pkg, const char *apk_path) {
    ApkSignResult r = inspect_apk_v2_sign(apk_path);
    std::vector<std::string> shared;
    if (r.ok) {
        char line[1024];
        while (fgets(line, sizeof(line), stdin)) {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            // pm list packages -f format: package:/path/to/base.apk=com.example.pkg
            if (s.rfind("package:", 0) == 0) s = s.substr(8);
            size_t eq = s.rfind('=');
            if (eq == std::string::npos || eq == 0 || eq + 1 >= s.size()) continue;
            std::string p_path = s.substr(0, eq);
            std::string p_name = s.substr(eq + 1);
            if (p_name == target_pkg) continue;
            ApkSignResult other = inspect_apk_v2_sign(p_path.c_str());
            if (other.ok && other.size == r.size && other.hash == r.hash) {
                shared.push_back(p_name);
            }
        }
    }

    printf("{\"ok\":%s,\"compatible\":%s,\"size\":%u,\"hash\":\"%s\",\"has_v1\":%s,"
           "\"unexpected_block\":%s,\"v2_blocks\":%d,\"error\":\"%s\",\"shared_count\":%zu,\"shared_pkgs\":[",
           r.ok ? "true" : "false",
           r.compatible ? "true" : "false",
           r.size, r.hash.c_str(),
           r.has_v1 ? "true" : "false",
           r.unexpected_block ? "true" : "false",
           r.v2_blocks,
           json_escape(r.error).c_str(),
           shared.size());
    size_t limit = shared.size() < 12 ? shared.size() : 12;
    for (size_t i = 0; i < limit; ++i) {
        if (i > 0) printf(",");
        printf("\"%s\"", json_escape(shared[i]).c_str());
    }
    printf("]}\n");
    return 0;
}

static int cmd_dm_set(const char *apk_path) {
    ApkSignResult r = inspect_apk_v2_sign(apk_path);
    if (!r.ok || !r.compatible || r.hash.size() != 64) {
        fprintf(stderr, "apk incompatible with kernel dynamic-manager: %s (size=%u v1=%d unexpected=%d v2=%d)\n",
                r.error.c_str(), r.size, r.has_v1 ? 1 : 0, r.unexpected_block ? 1 : 0, r.v2_blocks);
        return 1;
    }
    int fd = open_ksu_fd();
    if (fd < 0) {
        fprintf(stderr, "failed to acquire ksu driver fd\n");
        return 2;
    }
    struct ksu_dynamic_manager_cmd cmd = {};
    cmd.operation = DYNAMIC_MANAGER_OP_SET_SYNCHRONOUS;
    cmd.size = r.size;
    memcpy(cmd.hash, r.hash.data(), 64);
    int ret = ioctl(fd, KSU_IOCTL_DYNAMIC_MANAGER, &cmd);
    int err = errno;
    close(fd);
    if (ret < 0) {
        fprintf(stderr, "DYNAMIC_MANAGER_OP_SET_SYNCHRONOUS failed: %s (%d)\n", strerror(err), err);
        return 3;
    }
    write_dm_owned(true);
    printf("ok size=%u hash=%s\n", r.size, r.hash.c_str());
    return 0;
}

static int cmd_dm_clear() {
    int fd = open_ksu_fd();
    if (fd < 0) {
        fprintf(stderr, "failed to acquire ksu driver fd\n");
        return 2;
    }
    struct ksu_dynamic_manager_cmd cmd = {};
    cmd.operation = DYNAMIC_MANAGER_OP_WIPE;
    int ret = ioctl(fd, KSU_IOCTL_DYNAMIC_MANAGER, &cmd);
    int err = errno;
    close(fd);
    if (ret < 0) {
        fprintf(stderr, "DYNAMIC_MANAGER_OP_WIPE failed: %s (%d)\n", strerror(err), err);
        return 3;
    }
    write_dm_owned(false);
    printf("ok cleared\n");
    return 0;
}

static int cmd_dm_get() {
    int fd = open_ksu_fd();
    if (fd < 0) {
        printf("{\"active\":false,\"size\":0,\"hash\":\"\",\"owned\":%s}\n", is_dm_owned() ? "true" : "false");
        return 0;
    }
    struct ksu_dynamic_manager_cmd cmd = {};
    cmd.operation = DYNAMIC_MANAGER_OP_GET;
    int ret = ioctl(fd, KSU_IOCTL_DYNAMIC_MANAGER, &cmd);
    close(fd);
    if (ret < 0) {
        printf("{\"active\":false,\"size\":0,\"hash\":\"\",\"owned\":%s}\n", is_dm_owned() ? "true" : "false");
        return 0;
    }
    char h[65];
    memcpy(h, cmd.hash, 64);
    h[64] = '\0';
    printf("{\"active\":true,\"size\":%u,\"hash\":\"%s\",\"owned\":%s}\n",
           cmd.size, json_escape(h).c_str(), is_dm_owned() ? "true" : "false");
    return 0;
}

static int cmd_status() {
    std::string kmi = detect_kmi();
    bool ko_loaded = is_ko_loaded();
    std::string ko_uid_str, ko_status_str;
    bool supported = ko_loaded && read_text_file(kKoUidPath, ko_uid_str);
    uint32_t ko_uid = supported ? static_cast<uint32_t>(strtoul(ko_uid_str.c_str(), nullptr, 10)) : 0u;
    if (ko_loaded) read_text_file(kKoStatusPath, ko_status_str);

    uint32_t ksu_version = 0;
    bool dm_active = false;
    uint32_t dm_size = 0;
    char dm_hash[65] = {};

    int fd = open_ksu_fd();
    if (fd >= 0) {
        struct ksu_get_info_cmd info = {};
        if (ioctl(fd, KSU_IOCTL_GET_INFO, &info) == 0) ksu_version = info.version;
        struct ksu_dynamic_manager_cmd dm = {};
        dm.operation = DYNAMIC_MANAGER_OP_GET;
        if (ioctl(fd, KSU_IOCTL_DYNAMIC_MANAGER, &dm) == 0) {
            dm_active = true;
            dm_size = dm.size;
            memcpy(dm_hash, dm.hash, 64);
        }
        close(fd);
    }

    std::string err_str = supported ? "" : (ko_loaded ? "sysfs_unavailable" : "ko_not_loaded");
    printf("{\"supported\":%s,\"uid\":%u,\"ksu_version\":%u,\"kmi\":\"%s\",\"ko_loaded\":%s,"
           "\"ko_status\":\"%s\",\"dm_active\":%s,\"dm_size\":%u,\"dm_hash\":\"%s\",\"dm_owned\":%s,\"error\":\"%s\"}\n",
           supported ? "true" : "false",
           ko_uid,
           ksu_version,
           json_escape(kmi).c_str(),
           ko_loaded ? "true" : "false",
           json_escape(ko_status_str).c_str(),
           dm_active ? "true" : "false",
           dm_size,
           dm_active ? json_escape(dm_hash).c_str() : "",
           is_dm_owned() ? "true" : "false",
           json_escape(err_str).c_str());
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
                "usage: %s <set UID|get|clear|status|kmi|apk-sign APK|dm-get|dm-set APK|dm-clear|dm-check PKG APK|parse-axml>\n",
                argv[0]);
        return 1;
    }
    const char *sub = argv[1];
    if (strcmp(sub, "set") == 0 && argc >= 3) return cmd_set(argv[2]);
    if (strcmp(sub, "get") == 0) return cmd_get();
    if (strcmp(sub, "clear") == 0) return cmd_clear();
    if (strcmp(sub, "status") == 0) return cmd_status();
    if (strcmp(sub, "kmi") == 0) {
        printf("%s\n", detect_kmi().c_str());
        return 0;
    }
    if (strcmp(sub, "apk-sign") == 0 && argc >= 3) return cmd_apk_sign(argv[2]);
    if (strcmp(sub, "dm-get") == 0) return cmd_dm_get();
    if (strcmp(sub, "dm-set") == 0 && argc >= 3) return cmd_dm_set(argv[2]);
    if (strcmp(sub, "dm-clear") == 0) return cmd_dm_clear();
    if (strcmp(sub, "dm-check") == 0 && argc >= 4) return cmd_dm_check(argv[2], argv[3]);
    if (strcmp(sub, "parse-axml") == 0) return cmd_parse_axml();
    fprintf(stderr, "unknown command: %s\n", sub);
    return 1;
}
