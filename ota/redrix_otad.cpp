// redrix_otad.cpp — In-system Lossless OTA Staging Daemon + Web UI for
// HP Elite Dragonfly Chromebook (redrix) running Googlebook OS (Android 17).
//
// Stages verified .gota packages into the unallocated tail of /dev/block/by-name/super
// (offset 9 GiB, capacity 3 GiB), leaving userdata (p1) 100% untouched.
// On reboot, trampoline (p2) verifies SHA-256 again, flashes updated partitions/boot files,
// clears the staging header, writes result status at 9 GiB - 4 KiB, and kexecs into OS.

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <unistd.h>

#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#define LOG_TAG "redrix-otad"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

static constexpr const char* kSuperDev = "/dev/block/by-name/super";
static constexpr uint64_t kStatusOffset = 9663672320ULL;   // 9 GiB - 4 KiB
static constexpr uint64_t kStagingOffset = 9663676416ULL;  // 9 GiB
static constexpr uint64_t kStagingMax = 3221225472ULL;     // 3 GiB
static constexpr uint64_t kHeaderSize = 4096ULL;
static constexpr uint64_t kKpartMax = 67108864ULL;         // 64 MiB
static constexpr int kListenPort = 18080;
static constexpr int kIdleTimeoutSec = 180;

static std::atomic<int> g_active_conns{0};
static std::atomic<int64_t> g_last_activity{0};
static std::atomic<bool> g_shutdown_requested{false};

static int64_t monotonic_sec() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec;
}

// Hardcoded redrix super LP bounds (must match trampoline/init & lpinfo.py)
struct PartLimit {
    const char* name;
    uint64_t offset;
    uint64_t max_bytes;
};
static constexpr PartLimit kSuperParts[] = {
    {"system_a",      1048576ULL,    1137463296ULL},
    {"product_a",     6016729088ULL, 1974697984ULL},
    {"system_ext_a",  7992246272ULL, 169496576ULL},
    {"system_dlkm_a", 8162115584ULL, 9248768ULL},
    {"vendor_dlkm_a", 8171552768ULL, 106217472ULL},
    {"vendor_a",      8278507520ULL, 947933184ULL},
};

// ============================================================================
// Minimal RFC 6234 SHA-256 (zero external deps)
// ============================================================================
class Sha256 {
public:
    Sha256() { reset(); }
    void reset() {
        h_[0] = 0x6a09e667; h_[1] = 0xbb67ae85; h_[2] = 0x3c6ef372; h_[3] = 0xa54ff53a;
        h_[4] = 0x510e527f; h_[5] = 0x9b05688c; h_[6] = 0x1f83d9ab; h_[7] = 0x5be0cd19;
        bitlen_ = 0;
        buflen_ = 0;
    }
    void update(const uint8_t* data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            buf_[buflen_++] = data[i];
            if (buflen_ == 64) {
                transform(buf_);
                bitlen_ += 512;
                buflen_ = 0;
            }
        }
    }
    std::string hex() {
        uint8_t hash[32];
        finalize(hash);
        static const char kHex[] = "0123456789abcdef";
        std::string out(64, '0');
        for (int i = 0; i < 32; ++i) {
            out[2 * i] = kHex[hash[i] >> 4];
            out[2 * i + 1] = kHex[hash[i] & 0xf];
        }
        return out;
    }

private:
    static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

    void transform(const uint8_t block[64]) {
        static const uint32_t k[64] = {
            0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
            0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
            0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
            0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
            0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
        };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = ((uint32_t)block[i*4] << 24) | ((uint32_t)block[i*4+1] << 16) |
                   ((uint32_t)block[i*4+2] << 8) | (uint32_t)block[i*4+3];
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i-15], 7) ^ rotr(w[i-15], 18) ^ (w[i-15] >> 3);
            uint32_t s1 = rotr(w[i-2], 17) ^ rotr(w[i-2], 19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h_[0], b=h_[1], c=h_[2], d=h_[3], e=h_[4], f=h_[5], g=h_[6], h=h_[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = h + S1 + ch + k[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0]+=a; h_[1]+=b; h_[2]+=c; h_[3]+=d; h_[4]+=e; h_[5]+=f; h_[6]+=g; h_[7]+=h;
    }

    void finalize(uint8_t hash[32]) {
        uint64_t total_bits = bitlen_ + buflen_ * 8;
        buf_[buflen_++] = 0x80;
        if (buflen_ > 56) {
            while (buflen_ < 64) buf_[buflen_++] = 0;
            transform(buf_);
            buflen_ = 0;
        }
        while (buflen_ < 56) buf_[buflen_++] = 0;
        for (int i = 7; i >= 0; --i) {
            buf_[buflen_++] = (uint8_t)((total_bits >> (i * 8)) & 0xff);
        }
        transform(buf_);
        for (int i = 0; i < 8; ++i) {
            hash[i*4]   = (uint8_t)(h_[i] >> 24);
            hash[i*4+1] = (uint8_t)(h_[i] >> 16);
            hash[i*4+2] = (uint8_t)(h_[i] >> 8);
            hash[i*4+3] = (uint8_t)(h_[i]);
        }
    }

    uint32_t h_[8];
    uint64_t bitlen_;
    uint8_t buf_[64];
    size_t buflen_;
};

// ============================================================================
// Utilities
// ============================================================================
static std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
        }
    }
    return out;
}

static bool is_hex64(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static bool parse_u64(const std::string& s, uint64_t* out) {
    if (s.empty()) return false;
    char* end = nullptr;
    errno = 0;
    unsigned long long v = strtoull(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0') return false;
    *out = (uint64_t)v;
    return true;
}

static std::vector<std::string> split_str(const std::string& s, char delim) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : s) {
        if (c == delim) {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    parts.push_back(cur);
    return parts;
}

static std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b-1] == ' ' || s[b-1] == '\t' || s[b-1] == '\r' || s[b-1] == '\n')) --b;
    return s.substr(a, b - a);
}

static bool pwrite_all(int fd, const void* buf, size_t len, uint64_t off) {
    const uint8_t* p = (const uint8_t*)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pwrite(fd, p + done, len - done, (off_t)(off + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

static bool pread_all(int fd, void* buf, size_t len, uint64_t off) {
    uint8_t* p = (uint8_t*)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, (off_t)(off + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        done += (size_t)n;
    }
    return true;
}

static bool send_all(int fd, const void* buf, size_t len) {
    const uint8_t* p = (const uint8_t*)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = send(fd, p + done, len - done, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        done += (size_t)n;
    }
    return true;
}

static std::string get_sysprop(const char* key) {
    char val[PROP_VALUE_MAX] = {0};
    if (__system_property_get(key, val) > 0) return std::string(val);
    return "";
}

// ============================================================================
// OTA Header Parsing & Validation
// ============================================================================
struct OtaEntry {
    std::string type;
    std::string name;
    uint64_t data_offset = 0;
    uint64_t data_size = 0;
    uint64_t raw_size = 0;
    std::string raw_sha256;
    std::string comp;
    std::string extra;
};

struct OtaHeader {
    std::string build_id;
    std::string description;
    std::string target_device;
    uint64_t total_payload_bytes = 0;
    std::string payload_sha256;
    std::vector<OtaEntry> entries;
};

static bool parse_and_validate_header(const uint8_t hdr[kHeaderSize], OtaHeader* out, std::string* err) {
    std::string text;
    text.reserve(kHeaderSize);
    for (size_t i = 0; i < kHeaderSize; ++i) {
        if (hdr[i] == 0) break;
        text.push_back((char)hdr[i]);
    }
    std::istringstream iss(text);
    std::string line;
    std::map<std::string, std::string> kv;
    bool first = true;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (first) {
            first = false;
            if (line != "MAGIC=REDRIX_OTA_V1") {
                *err = "Invalid OTA magic (expected MAGIC=REDRIX_OTA_V1)";
                return false;
            }
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        kv[line.substr(0, eq)] = line.substr(eq + 1);
    }
    if (first) {
        *err = "Empty OTA header";
        return false;
    }

    out->build_id = kv["BUILD_ID"];
    out->description = kv["DESCRIPTION"];
    out->target_device = kv["TARGET_DEVICE"];
    out->payload_sha256 = kv["PAYLOAD_SHA256"];

    if (out->target_device != "redrix") {
        *err = "Target device mismatch: " + out->target_device;
        return false;
    }
    if (!parse_u64(kv["TOTAL_PAYLOAD_BYTES"], &out->total_payload_bytes) ||
        out->total_payload_bytes == 0 ||
        out->total_payload_bytes + kHeaderSize > kStagingMax) {
        *err = "Invalid TOTAL_PAYLOAD_BYTES (max 3 GiB)";
        return false;
    }
    if (!is_hex64(out->payload_sha256)) {
        *err = "Invalid PAYLOAD_SHA256";
        return false;
    }
    uint64_t count = 0;
    if (!parse_u64(kv["ENTRY_COUNT"], &count) || count == 0 || count > 16) {
        *err = "Invalid ENTRY_COUNT (must be 1..16)";
        return false;
    }

    out->entries.clear();
    for (uint64_t i = 0; i < count; ++i) {
        std::string key = "ENTRY_" + std::to_string(i);
        auto it = kv.find(key);
        if (it == kv.end()) {
            *err = "Missing " + key;
            return false;
        }
        auto f = split_str(it->second, '|');
        if (f.size() < 7) {
            *err = "Malformed " + key;
            return false;
        }
        OtaEntry e;
        e.type = f[0];
        e.name = f[1];
        if (!parse_u64(f[2], &e.data_offset) || !parse_u64(f[3], &e.data_size) ||
            !parse_u64(f[4], &e.raw_size)) {
            *err = "Invalid numeric field in " + key;
            return false;
        }
        e.raw_sha256 = f[5];
        e.comp = f[6];
        e.extra = (f.size() >= 8) ? f[7] : "";

        if (!is_hex64(e.raw_sha256)) {
            *err = "Invalid raw_sha256 in " + key;
            return false;
        }
        if (e.comp != "gzip" && e.comp != "raw") {
            *err = "Unsupported compression in " + key;
            return false;
        }
        if (e.data_offset < kHeaderSize || e.data_size == 0 ||
            e.data_offset + e.data_size > out->total_payload_bytes + kHeaderSize) {
            *err = "Entry data range out of bounds in " + key;
            return false;
        }
        if (e.type == "super_part") {
            bool allowed_name = false;
            uint64_t t_off = 0, t_max = 0;
            for (const auto& lim : kSuperParts) {
                if (e.name == lim.name) {
                    allowed_name = true;
                    t_off = lim.offset;
                    t_max = lim.max_bytes;
                    break;
                }
            }
            if (!allowed_name) {
                *err = "Disallowed super partition: " + e.name;
                return false;
            }
            // Optional cross-version LP override: extra="off=<bytes>:max=<bytes>"
            if (e.extra.rfind("off=", 0) == 0) {
                size_t mpos = e.extra.find(":max=");
                if (mpos == std::string::npos ||
                    !parse_u64(e.extra.substr(4, mpos - 4), &t_off) ||
                    !parse_u64(e.extra.substr(mpos + 5), &t_max)) {
                    *err = "Malformed off=:max= bounds in " + key;
                    return false;
                }
            }
            if (t_off < 1048576ULL || (t_off % 4096ULL) != 0 ||
                e.raw_size == 0 || e.raw_size > t_max ||
                t_off + e.raw_size > kStatusOffset) {
                *err = "Partition " + e.name + " range out of safe super bounds";
                return false;
            }
        } else if (e.type == "super_lp_hdr") {
            if (e.raw_size != 1048576ULL) {
                *err = "super_lp_hdr raw_size must be 1048576";
                return false;
            }
        } else if (e.type == "boot_file") {
            if (e.name != "gbos_kernel" && e.name != "gbos_initrd.img" && e.name != "gbos_cmdline.txt") {
                *err = "Disallowed boot_file: " + e.name;
                return false;
            }
            if (e.raw_size == 0 || e.raw_size > 128ULL * 1024 * 1024) {
                *err = "boot_file size out of bounds: " + e.name;
                return false;
            }
        } else if (e.type == "kpart") {
            if (e.raw_size == 0 || e.raw_size > kKpartMax) {
                *err = "kpart size out of bounds";
                return false;
            }
        } else {
            *err = "Unknown entry type: " + e.type;
            return false;
        }
        out->entries.push_back(e);
    }
    return true;
}

// ============================================================================
// Global OTA State
// ============================================================================
struct GlobalState {
    std::mutex mu;
    bool busy = false;
    std::string state = "idle";  // idle | downloading | staging | verifying | ready | error
    std::string message = "就绪";
    uint64_t bytes_done = 0;
    uint64_t bytes_total = 0;
};
static GlobalState g_state;
static std::mutex g_disk_mu;

static void set_state(const std::string& st, const std::string& msg, uint64_t done, uint64_t total, bool busy) {
    std::lock_guard<std::mutex> lk(g_state.mu);
    g_state.busy = busy;
    g_state.state = st;
    g_state.message = msg;
    g_state.bytes_done = done;
    g_state.bytes_total = total;
}

static bool read_staged_header(OtaHeader* out) {
    std::lock_guard<std::mutex> lk(g_disk_mu);
    int fd = open(kSuperDev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    uint8_t buf[kHeaderSize];
    bool ok = pread_all(fd, buf, kHeaderSize, kStagingOffset);
    close(fd);
    if (!ok) return false;
    std::string err;
    return parse_and_validate_header(buf, out, &err);
}

struct LastResult {
    bool present = false;
    std::string status;
    std::string build_id;
    std::string message;
};

static LastResult read_last_result() {
    LastResult res;
    std::lock_guard<std::mutex> lk(g_disk_mu);
    int fd = open(kSuperDev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return res;
    uint8_t buf[kHeaderSize];
    bool ok = pread_all(fd, buf, kHeaderSize, kStatusOffset);
    close(fd);
    if (!ok) return res;

    std::string text;
    for (size_t i = 0; i < kHeaderSize && buf[i] != 0; ++i) text.push_back((char)buf[i]);
    std::istringstream iss(text);
    std::string line;
    bool first = true;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) {
            first = false;
            if (line != "RESULT_MAGIC=REDRIX_OTA_RES_V1") return res;
            res.present = true;
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "STATUS") res.status = v;
        else if (k == "BUILD_ID") res.build_id = v;
        else if (k == "MESSAGE") res.message = v;
    }
    return res;
}

static bool clear_staged_header(std::string* err) {
    std::lock_guard<std::mutex> lk(g_disk_mu);
    int fd = open(kSuperDev, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        *err = std::string("open super failed: ") + strerror(errno);
        return false;
    }
    uint8_t zeros[kHeaderSize];
    memset(zeros, 0, sizeof(zeros));
    bool ok = pwrite_all(fd, zeros, kHeaderSize, kStagingOffset) && (fsync(fd) == 0);
    if (!ok) *err = std::string("clear header failed: ") + strerror(errno);
    close(fd);
    return ok;
}

static void schedule_reboot() {
    LOGI("Scheduling graceful reboot (sys.powerctl=reboot,redrix_ota) in 1.5s...");
    std::thread([]() {
        usleep(1500 * 1000);
        sync();
        int rc = __system_property_set("sys.powerctl", "reboot,redrix_ota");
        LOGI("__system_property_set(sys.powerctl) returned %d", rc);
    }).detach();
}

// ============================================================================
// Generic Stream-to-Super Staging Core
// Reader callback returns >0 bytes read, 0 on EOF, <0 on error.
// ============================================================================
template <typename ReadFn>
static bool stage_ota_from_stream(ReadFn read_fn, bool auto_reboot, std::string* out_build_id, std::string* err) {
    {
        std::lock_guard<std::mutex> lk(g_state.mu);
        if (g_state.busy) {
            *err = "Another OTA operation is already in progress";
            return false;
        }
        g_state.busy = true;
        g_state.state = "staging";
        g_state.message = "正在读取并校验 OTA 包头...";
        g_state.bytes_done = 0;
        g_state.bytes_total = 0;
    }

    auto fail = [&](const std::string& msg) -> bool {
        LOGE("Stage failed: %s", msg.c_str());
        *err = msg;
        set_state("error", msg, 0, 0, false);
        return false;
    };

    // 1. Read exact 4096-byte header
    uint8_t hdr_buf[kHeaderSize];
    size_t hdr_got = 0;
    while (hdr_got < kHeaderSize) {
        ssize_t n = read_fn(hdr_buf + hdr_got, kHeaderSize - hdr_got);
        if (n <= 0) return fail("OTA 包头不完整或读取失败");
        hdr_got += (size_t)n;
    }

    OtaHeader hdr;
    std::string verr;
    if (!parse_and_validate_header(hdr_buf, &hdr, &verr)) {
        return fail("OTA 包头校验失败: " + verr);
    }
    *out_build_id = hdr.build_id;
    LOGI("Staging OTA build=%s payload=%llu entries=%zu",
         hdr.build_id.c_str(), (unsigned long long)hdr.total_payload_bytes, hdr.entries.size());

    set_state("staging", "正在写入暂存区 (" + hdr.build_id + ")...", 0, hdr.total_payload_bytes, true);

    std::lock_guard<std::mutex> disk_lk(g_disk_mu);
    int fd = open(kSuperDev, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return fail(std::string("无法打开 super 分区: ") + strerror(errno));
    }

    // 2. Clear staging header BEFORE writing payload (power-loss safe!)
    uint8_t zeros[kHeaderSize];
    memset(zeros, 0, sizeof(zeros));
    if (!pwrite_all(fd, zeros, kHeaderSize, kStagingOffset) || fsync(fd) != 0) {
        close(fd);
        return fail(std::string("清空旧暂存头失败: ") + strerror(errno));
    }

    // 3. Stream payload into super at kStagingOffset + kHeaderSize
    constexpr size_t kBufSz = 1024 * 1024;
    std::vector<uint8_t> buf(kBufSz);
    Sha256 stream_sha;
    uint64_t written = 0;
    while (written < hdr.total_payload_bytes) {
        size_t want = (size_t)std::min<uint64_t>(kBufSz, hdr.total_payload_bytes - written);
        ssize_t n = read_fn(buf.data(), want);
        if (n <= 0) {
            close(fd);
            return fail("OTA 数据流中断 (" + std::to_string(written) + "/" +
                        std::to_string(hdr.total_payload_bytes) + ")");
        }
        stream_sha.update(buf.data(), (size_t)n);
        if (!pwrite_all(fd, buf.data(), (size_t)n, kStagingOffset + kHeaderSize + written)) {
            int e = errno;
            close(fd);
            return fail(std::string("写入 super 暂存区失败: ") + strerror(e));
        }
        written += (uint64_t)n;
        set_state("staging", "正在写入暂存区 (" + hdr.build_id + ")...", written, hdr.total_payload_bytes, true);
    }

    if (fsync(fd) != 0) {
        int e = errno;
        close(fd);
        return fail(std::string("fsync 失败: ") + strerror(e));
    }

    std::string got_stream_sha = stream_sha.hex();
    if (got_stream_sha != hdr.payload_sha256) {
        close(fd);
        return fail("数据流 SHA-256 校验失败 (包可能损坏)");
    }

    // 4. Readback SHA-256 verification from NVMe super!
    set_state("verifying", "正在从 SSD 回读校验 SHA-256...", 0, hdr.total_payload_bytes, true);
    Sha256 rb_sha;
    uint64_t rb_done = 0;
    while (rb_done < hdr.total_payload_bytes) {
        size_t want = (size_t)std::min<uint64_t>(kBufSz, hdr.total_payload_bytes - rb_done);
        if (!pread_all(fd, buf.data(), want, kStagingOffset + kHeaderSize + rb_done)) {
            int e = errno;
            close(fd);
            return fail(std::string("SSD 回读失败: ") + strerror(e));
        }
        rb_sha.update(buf.data(), want);
        rb_done += want;
        set_state("verifying", "正在从 SSD 回读校验 SHA-256...", rb_done, hdr.total_payload_bytes, true);
    }
    std::string got_rb_sha = rb_sha.hex();
    if (got_rb_sha != hdr.payload_sha256) {
        close(fd);
        return fail("SSD 回读 SHA-256 不一致! 请重试");
    }

    // 5. Atomically commit 4096-byte staging header
    if (!pwrite_all(fd, hdr_buf, kHeaderSize, kStagingOffset) || fsync(fd) != 0) {
        int e = errno;
        close(fd);
        return fail(std::string("提交 OTA 暂存头失败: ") + strerror(e));
    }
    close(fd);

    LOGI("OTA staged and readback-verified OK! build=%s sha=%s",
         hdr.build_id.c_str(), got_rb_sha.c_str());
    set_state("ready", "校验通过！已就绪，点击重启即可无损安装 (" + hdr.build_id + ")",
              hdr.total_payload_bytes, hdr.total_payload_bytes, false);

    if (auto_reboot) {
        schedule_reboot();
    }
    return true;
}

// ============================================================================
// Minimal HTTP/1.1 Client (for POST /api/pull)
// ============================================================================
static bool pull_from_url(const std::string& url, bool auto_reboot, std::string* err) {
    if (url.rfind("http://", 0) != 0) {
        *err = "目前仅支持 http:// 局域网/直连地址";
        set_state("error", *err, 0, 0, false);
        return false;
    }
    std::string rest = url.substr(7);
    std::string hostport, path = "/";
    size_t slash = rest.find('/');
    if (slash == std::string::npos) {
        hostport = rest;
    } else {
        hostport = rest.substr(0, slash);
        path = rest.substr(slash);
    }
    std::string host = hostport, port = "80";
    size_t colon = hostport.rfind(':');
    if (colon != std::string::npos) {
        host = hostport.substr(0, colon);
        port = hostport.substr(colon + 1);
    }

    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int gai = getaddrinfo(host.c_str(), port.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        *err = std::string("无法解析主机: ") + host;
        set_state("error", *err, 0, 0, false);
        return false;
    }

    int sfd = -1;
    for (auto* p = res; p; p = p->ai_next) {
        sfd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sfd < 0) continue;
        struct timeval tv{30, 0};
        setsockopt(sfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(sfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(sfd, p->ai_addr, p->ai_addrlen) == 0) break;
        close(sfd);
        sfd = -1;
    }
    freeaddrinfo(res);
    if (sfd < 0) {
        *err = "无法连接到 " + host + ":" + port;
        set_state("error", *err, 0, 0, false);
        return false;
    }

    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + hostport +
                      "\r\nConnection: close\r\nUser-Agent: redrix-otad/1.0\r\n\r\n";
    if (!send_all(sfd, req.data(), req.size())) {
        close(sfd);
        *err = "发送 HTTP 请求失败";
        set_state("error", *err, 0, 0, false);
        return false;
    }

    // Read HTTP response headers
    std::string hdr_raw;
    char ch;
    while (hdr_raw.size() < 16384) {
        ssize_t n = recv(sfd, &ch, 1, 0);
        if (n <= 0) break;
        hdr_raw.push_back(ch);
        if (hdr_raw.size() >= 4 && hdr_raw.compare(hdr_raw.size() - 4, 4, "\r\n\r\n") == 0) break;
    }
    size_t eol = hdr_raw.find("\r\n");
    if (eol == std::string::npos || hdr_raw.find(" 200 ") == std::string::npos) {
        std::string status_line = (eol != std::string::npos) ? hdr_raw.substr(0, eol) : "无响应";
        close(sfd);
        *err = "HTTP 下载失败: " + status_line;
        set_state("error", *err, 0, 0, false);
        return false;
    }

    std::string build_id;
    auto reader = [sfd](uint8_t* dst, size_t max_len) -> ssize_t {
        while (true) {
            ssize_t n = recv(sfd, dst, max_len, 0);
            if (n < 0 && errno == EINTR) continue;
            return n;
        }
    };
    bool ok = stage_ota_from_stream(reader, auto_reboot, &build_id, err);
    close(sfd);
    return ok;
}

// ============================================================================
// Embedded Web UI (http://127.0.0.1:18080/ or http://<chromebook-ip>:18080/)
// ============================================================================
static const char* kIndexHtml = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Googlebook OS 无损 OTA 更新</title>
<style>
  :root { --bg:#0f172a; --card:#1e293b; --fg:#f1f5f9; --muted:#94a3b8; --acc:#38bdf8; --ok:#22c55e; --err:#ef4444; --warn:#f59e0b; }
  * { box-sizing:border-box; }
  body { margin:0; font-family:system-ui,-apple-system,sans-serif; background:var(--bg); color:var(--fg); padding:24px; }
  .wrap { max-width:760px; margin:0 auto; }
  h1 { font-size:24px; margin:0 0 6px; }
  .sub { color:var(--muted); font-size:13px; margin-bottom:20px; }
  .card { background:var(--card); border-radius:14px; padding:18px 20px; margin-bottom:16px; border:1px solid #334155; }
  .card h2 { font-size:16px; margin:0 0 12px; color:#e2e8f0; }
  .row { display:flex; gap:10px; align-items:center; flex-wrap:wrap; }
  input[type=text], input[type=file] { flex:1; min-width:220px; padding:10px 12px; border-radius:8px; border:1px solid #475569; background:#0f172a; color:var(--fg); font-size:14px; }
  button { padding:10px 16px; border-radius:8px; border:none; font-size:14px; font-weight:600; cursor:pointer; background:var(--acc); color:#0f172a; }
  button:disabled { opacity:.45; cursor:not-allowed; }
  button.ok { background:var(--ok); }
  button.danger { background:var(--err); color:#fff; }
  button.sec { background:#475569; color:#fff; }
  .bar-bg { height:10px; background:#0f172a; border-radius:99px; overflow:hidden; margin-top:10px; }
  .bar { height:100%; width:0%; background:linear-gradient(90deg,#38bdf8,#22c55e); transition:width .2s; }
  .kv { font-size:13px; line-height:1.7; color:#cbd5e1; }
  .kv b { color:#f8fafc; }
  .badge { display:inline-block; padding:2px 8px; border-radius:99px; font-size:12px; font-weight:600; }
  .b-ok { background:rgba(34,197,94,.2); color:var(--ok); }
  .b-err { background:rgba(239,68,68,.2); color:var(--err); }
  .b-run { background:rgba(56,189,248,.2); color:var(--acc); }
  .b-idle { background:rgba(148,163,184,.2); color:var(--muted); }
  ul.entries { margin:6px 0 0 18px; padding:0; font-size:13px; color:#cbd5e1; }
  code { background:#0f172a; padding:2px 6px; border-radius:4px; font-size:12px; }
</style>
</head>
<body>
<div class="wrap">
  <h1>Googlebook OS 无损 OTA 更新</h1>
  <div class="sub">HP Elite Dragonfly Chromebook (redrix) · 写入 super 尾部 3 GiB 暂存区 · <b>保留全部 userdata</b></div>

  <div class="card">
    <h2>当前状态</h2>
    <div class="kv">
      <div>状态：<span id="stBadge" class="badge b-idle">加载中...</span> <span id="stMsg"></span></div>
      <div>系统版本：<code id="fp">-</code></div>
      <div>上次更新记录：<span id="lastRes">无</span></div>
    </div>
    <div class="bar-bg"><div id="bar" class="bar"></div></div>
  </div>

  <div class="card" id="stagedCard" style="display:none">
    <h2>已暂存且校验通过的更新包</h2>
    <div class="kv" id="stagedInfo"></div>
    <ul class="entries" id="stagedEntries"></ul>
    <div class="row" style="margin-top:14px">
      <button class="ok" id="btnReboot" onclick="doReboot()">立即重启并自动安装</button>
      <button class="sec" id="btnClear" onclick="doClear()">取消暂存</button>
    </div>
  </div>

  <div class="card">
    <h2>方式一：上传本地 .gota 更新包</h2>
    <div class="row">
      <input type="file" id="fileInput" accept=".gota">
      <button id="btnUpload" onclick="doUpload()">上传并校验</button>
    </div>
  </div>

  <div class="card">
    <h2>方式二：从局域网 HTTP 地址拉取 .gota</h2>
    <div class="row">
      <input type="text" id="urlInput" placeholder="http://172.25.x.x:8000/redrix_ota.gota">
      <button id="btnPull" onclick="doPull()">拉取并校验</button>
    </div>
  </div>
</div>
<script>
const $ = id => document.getElementById(id);
let uploading = false;

async function refresh() {
  try {
    const r = await fetch('/api/status');
    const d = await r.json();
    $('fp').textContent = d.fingerprint || '-';
    if (!uploading) {
      const b = $('stBadge');
      b.textContent = d.state;
      b.className = 'badge ' + (d.state==='ready'?'b-ok':d.state==='error'?'b-err':(d.state==='idle'?'b-idle':'b-run'));
      $('stMsg').textContent = d.message || '';
      const pct = d.bytes_total > 0 ? Math.min(100, Math.round(d.bytes_done * 100 / d.bytes_total)) : (d.state==='ready'?100:0);
      $('bar').style.width = pct + '%';
    }
    if (d.last_result && d.last_result.present) {
      $('lastRes').innerHTML = '<b>' + d.last_result.status + '</b> · ' + d.last_result.build_id + ' (' + d.last_result.message + ')';
    } else {
      $('lastRes').textContent = '尚无 OTA 安装记录';
    }
    if (d.staged && d.staged.present) {
      $('stagedCard').style.display = '';
      $('stagedInfo').innerHTML =
        '<div><b>Build ID：</b>' + d.staged.build_id + '</div>' +
        '<div><b>说明：</b>' + d.staged.description + '</div>' +
        '<div><b>大小：</b>' + (d.staged.payload_bytes/1048576).toFixed(2) + ' MiB</div>';
      $('stagedEntries').innerHTML = d.staged.entries.map(e =>
        '<li><code>' + e.type + '</code> <b>' + e.name + '</b> (' + (e.raw_size/1048576).toFixed(2) + ' MiB, ' + e.comp + ')</li>'
      ).join('');
    } else {
      $('stagedCard').style.display = 'none';
    }
    const busy = d.busy || uploading;
    $('btnUpload').disabled = busy;
    $('btnPull').disabled = busy;
  } catch (e) {}
}

function doUpload() {
  const f = $('fileInput').files[0];
  if (!f) { alert('请先选择 .gota 文件'); return; }
  uploading = true;
  $('btnUpload').disabled = true;
  $('stBadge').className = 'badge b-run';
  $('stBadge').textContent = 'uploading';
  $('stMsg').textContent = '正在上传 ' + f.name + '...';

  const xhr = new XMLHttpRequest();
  xhr.open('POST', '/api/stage');
  xhr.upload.onprogress = e => {
    if (e.lengthComputable) {
      const p = Math.round(e.loaded * 100 / e.total);
      $('bar').style.width = p + '%';
      $('stMsg').textContent = '正在上传并写入暂存区: ' + p + '% (' + (e.loaded/1048576).toFixed(1) + '/' + (e.total/1048576).toFixed(1) + ' MiB)';
    }
  };
  xhr.onload = () => {
    uploading = false;
    try {
      const res = JSON.parse(xhr.responseText);
      if (!res.ok) alert('失败: ' + res.error);
    } catch (e) {}
    refresh();
  };
  xhr.onerror = () => { uploading = false; alert('上传连接出错'); refresh(); };
  xhr.send(f);
}

async function doPull() {
  const u = $('urlInput').value.trim();
  if (!u) { alert('请输入 HTTP 地址'); return; }
  const r = await fetch('/api/pull', {
    method:'POST',
    headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'url=' + encodeURIComponent(u)
  });
  const d = await r.json();
  if (!d.ok) alert('拉取失败: ' + d.error);
  refresh();
}

async function doReboot() {
  if (!confirm('确认立即重启并自动安装已校验的 OTA 更新？（不会清除任何用户数据）')) return;
  const r = await fetch('/api/reboot', {method:'POST'});
  const d = await r.json();
  if (d.ok) {
    $('stBadge').className = 'badge b-ok';
    $('stBadge').textContent = 'rebooting';
    $('stMsg').textContent = '正在重启进入 Trampoline 自动刷入更新，请稍候...';
  } else {
    alert('重启失败: ' + d.error);
  }
}

async function doClear() {
  const r = await fetch('/api/clear', {method:'POST'});
  refresh();
}

refresh();
setInterval(refresh, 1200);
</script>
</body>
</html>
)HTML";

// ============================================================================
// Minimal HTTP/1.1 Server
// ============================================================================
static void send_http(int fd, int code, const char* status, const char* ctype, const std::string& body) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << code << " " << status << "\r\n"
        << "Content-Type: " << ctype << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n\r\n";
    std::string hdr = oss.str();
    send_all(fd, hdr.data(), hdr.size());
    if (!body.empty()) send_all(fd, body.data(), body.size());
}

static std::string build_status_json() {
    std::string st, msg;
    uint64_t done = 0, total = 0;
    bool busy = false;
    {
        std::lock_guard<std::mutex> lk(g_state.mu);
        busy = g_state.busy;
        st = g_state.state;
        msg = g_state.message;
        done = g_state.bytes_done;
        total = g_state.bytes_total;
    }

    OtaHeader staged;
    bool has_staged = !busy && read_staged_header(&staged);
    LastResult last = read_last_result();
    std::string fp = get_sysprop("ro.build.fingerprint");

    std::ostringstream oss;
    oss << "{"
        << "\"ok\":true,"
        << "\"busy\":" << (busy ? "true" : "false") << ","
        << "\"state\":\"" << json_escape(st) << "\","
        << "\"message\":\"" << json_escape(msg) << "\","
        << "\"bytes_done\":" << done << ","
        << "\"bytes_total\":" << total << ","
        << "\"fingerprint\":\"" << json_escape(fp) << "\","
        << "\"last_result\":{"
        << "\"present\":" << (last.present ? "true" : "false") << ","
        << "\"status\":\"" << json_escape(last.status) << "\","
        << "\"build_id\":\"" << json_escape(last.build_id) << "\","
        << "\"message\":\"" << json_escape(last.message) << "\""
        << "},"
        << "\"staged\":{\"present\":" << (has_staged ? "true" : "false");
    if (has_staged) {
        oss << ",\"build_id\":\"" << json_escape(staged.build_id) << "\""
            << ",\"description\":\"" << json_escape(staged.description) << "\""
            << ",\"payload_bytes\":" << staged.total_payload_bytes
            << ",\"payload_sha256\":\"" << staged.payload_sha256 << "\""
            << ",\"entries\":[";
        for (size_t i = 0; i < staged.entries.size(); ++i) {
            if (i) oss << ",";
            const auto& e = staged.entries[i];
            oss << "{\"type\":\"" << json_escape(e.type) << "\""
                << ",\"name\":\"" << json_escape(e.name) << "\""
                << ",\"raw_size\":" << e.raw_size
                << ",\"comp\":\"" << json_escape(e.comp) << "\"}";
        }
        oss << "]";
    }
    oss << "}}";
    return oss.str();
}

static std::string url_decode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') {
            out.push_back(' ');
        } else if (s[i] == '%' && i + 2 < s.size()) {
            char hex[3] = {s[i+1], s[i+2], 0};
            out.push_back((char)strtol(hex, nullptr, 16));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

static void handle_client(int cfd) {
    g_active_conns.fetch_add(1);
    g_last_activity.store(monotonic_sec());
    struct ConnGuard {
        ~ConnGuard() {
            g_last_activity.store(monotonic_sec());
            g_active_conns.fetch_sub(1);
        }
    } guard;

    struct timeval tv{60, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    std::string req_hdr;
    std::string prebuf;
    char tmp[4096];
    size_t hdr_end = std::string::npos;
    while (req_hdr.size() < 32768) {
        ssize_t n = recv(cfd, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
        req_hdr.append(tmp, (size_t)n);
        hdr_end = req_hdr.find("\r\n\r\n");
        if (hdr_end != std::string::npos) {
            prebuf = req_hdr.substr(hdr_end + 4);
            req_hdr.resize(hdr_end);
            break;
        }
    }
    if (hdr_end == std::string::npos) {
        close(cfd);
        return;
    }

    std::istringstream iss(req_hdr);
    std::string req_line;
    std::getline(iss, req_line);
    if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();
    auto parts = split_str(req_line, ' ');
    if (parts.size() < 2) {
        send_http(cfd, 400, "Bad Request", "application/json", "{\"ok\":false,\"error\":\"bad request\"}");
        close(cfd);
        return;
    }
    std::string method = parts[0];
    std::string full_path = parts[1];
    std::string path = full_path, query;
    size_t qpos = full_path.find('?');
    if (qpos != std::string::npos) {
        path = full_path.substr(0, qpos);
        query = full_path.substr(qpos + 1);
    }

    uint64_t content_length = 0;
    bool has_cl = false;
    bool expect_100 = false;
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t col = line.find(':');
        if (col == std::string::npos) continue;
        std::string k = trim(line.substr(0, col));
        std::string v = trim(line.substr(col + 1));
        std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c){ return std::tolower(c); });
        if (k == "content-length") {
            has_cl = parse_u64(v, &content_length);
        } else if (k == "expect") {
            std::string vl = v;
            std::transform(vl.begin(), vl.end(), vl.begin(), [](unsigned char c){ return std::tolower(c); });
            if (vl.find("100-continue") != std::string::npos) expect_100 = true;
        }
    }

    if (expect_100) {
        const char* c100 = "HTTP/1.1 100 Continue\r\n\r\n";
        send_all(cfd, c100, strlen(c100));
    }

    if (method == "GET" && path == "/") {
        send_http(cfd, 200, "OK", "text/html; charset=utf-8", kIndexHtml);
    } else if (method == "GET" && path == "/api/status") {
        send_http(cfd, 200, "OK", "application/json", build_status_json());
    } else if (method == "POST" && path == "/api/stage") {
        bool auto_reboot = (query.find("reboot=1") != std::string::npos);
        size_t pre_off = 0;
        uint64_t total_read = 0;
        auto reader = [&](uint8_t* dst, size_t max_len) -> ssize_t {
            if (has_cl && total_read >= content_length) return 0;
            size_t cap = max_len;
            if (has_cl && content_length - total_read < cap) {
                cap = (size_t)(content_length - total_read);
            }
            if (pre_off < prebuf.size()) {
                size_t avail = std::min(cap, prebuf.size() - pre_off);
                memcpy(dst, prebuf.data() + pre_off, avail);
                pre_off += avail;
                total_read += avail;
                return (ssize_t)avail;
            }
            while (true) {
                ssize_t n = recv(cfd, dst, cap, 0);
                if (n < 0 && errno == EINTR) continue;
                if (n > 0) total_read += (uint64_t)n;
                return n;
            }
        };
        std::string build_id, err;
        if (stage_ota_from_stream(reader, auto_reboot, &build_id, &err)) {
            std::string body = "{\"ok\":true,\"build_id\":\"" + json_escape(build_id) +
                               "\",\"rebooting\":" + (auto_reboot ? "true" : "false") + "}";
            send_http(cfd, 200, "OK", "application/json", body);
        } else {
            send_http(cfd, 400, "Bad Request", "application/json",
                      "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        }
    } else if (method == "POST" && path == "/api/pull") {
        std::string body = prebuf;
        while (has_cl && body.size() < content_length && body.size() < 8192) {
            ssize_t n = recv(cfd, tmp, std::min<size_t>(sizeof(tmp), content_length - body.size()), 0);
            if (n <= 0) break;
            body.append(tmp, (size_t)n);
        }
        std::string url;
        bool auto_reboot = (query.find("reboot=1") != std::string::npos);
        for (const auto& pair : split_str(body, '&')) {
            size_t eq = pair.find('=');
            if (eq == std::string::npos) continue;
            std::string k = pair.substr(0, eq), v = url_decode(pair.substr(eq + 1));
            if (k == "url") url = v;
            else if (k == "reboot" && v == "1") auto_reboot = true;
        }
        if (url.empty()) {
            send_http(cfd, 400, "Bad Request", "application/json", "{\"ok\":false,\"error\":\"missing url\"}");
        } else {
            {
                std::lock_guard<std::mutex> lk(g_state.mu);
                if (g_state.busy) {
                    send_http(cfd, 409, "Conflict", "application/json", "{\"ok\":false,\"error\":\"OTA busy\"}");
                    close(cfd);
                    return;
                }
            }
            std::thread([url, auto_reboot]() {
                std::string err;
                pull_from_url(url, auto_reboot, &err);
            }).detach();
            send_http(cfd, 200, "OK", "application/json", "{\"ok\":true,\"started\":true}");
        }
    } else if (method == "POST" && path == "/api/reboot") {
        OtaHeader staged;
        bool force = (query.find("force=1") != std::string::npos);
        if (!force && !read_staged_header(&staged)) {
            send_http(cfd, 400, "Bad Request", "application/json",
                      "{\"ok\":false,\"error\":\"当前没有已校验的待安装 OTA 更新\"}");
        } else {
            send_http(cfd, 200, "OK", "application/json", "{\"ok\":true,\"rebooting\":true}");
            schedule_reboot();
        }
    } else if (method == "POST" && path == "/api/clear") {
        std::string err;
        if (clear_staged_header(&err)) {
            set_state("idle", "已清除暂存的 OTA 更新", 0, 0, false);
            send_http(cfd, 200, "OK", "application/json", "{\"ok\":true}");
        } else {
            send_http(cfd, 500, "Internal Server Error", "application/json",
                      "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}");
        }
    } else if (method == "POST" && path == "/api/shutdown") {
        bool busy = false;
        {
            std::lock_guard<std::mutex> lk(g_state.mu);
            busy = g_state.busy;
        }
        if (busy) {
            send_http(cfd, 409, "Conflict", "application/json",
                      "{\"ok\":false,\"error\":\"OTA operation in progress\"}");
        } else {
            send_http(cfd, 200, "OK", "application/json", "{\"ok\":true,\"exiting\":true}");
            LOGI("Shutdown requested by Updater App, exiting cleanly (0 background footprint).");
            g_shutdown_requested.store(true);
        }
    } else {
        send_http(cfd, 404, "Not Found", "application/json", "{\"ok\":false,\"error\":\"not found\"}");
    }
    close(cfd);
}

int main() {
    signal(SIGPIPE, SIG_IGN);
    LOGI("Starting redrix_otad on port %d (super=%s, stage_off=%llu, max=%llu)",
         kListenPort, kSuperDev, (unsigned long long)kStagingOffset, (unsigned long long)kStagingMax);

    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) {
        LOGE("socket() failed: %s", strerror(errno));
        return 1;
    }
    int one = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(kListenPort);

    if (bind(sfd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        LOGE("bind(127.0.0.1:%d) failed: %s", kListenPort, strerror(errno));
        close(sfd);
        return 1;
    }
    if (listen(sfd, 16) != 0) {
        LOGE("listen() failed: %s", strerror(errno));
        close(sfd);
        return 1;
    }

    g_last_activity.store(monotonic_sec());
    LOGI("redrix_otad (on-demand) listening on http://127.0.0.1:%d/ (idle exit %ds)",
         kListenPort, kIdleTimeoutSec);
    while (!g_shutdown_requested.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sfd, &rfds);
        struct timeval tv{2, 0};
        int r = select(sfd + 1, &rfds, nullptr, nullptr, &tv);
        if (r > 0 && FD_ISSET(sfd, &rfds)) {
            struct sockaddr_in peer{};
            socklen_t plen = sizeof(peer);
            int cfd = accept(sfd, (struct sockaddr*)&peer, &plen);
            if (cfd >= 0) {
                g_last_activity.store(monotonic_sec());
                std::thread(handle_client, cfd).detach();
            }
        }
        bool busy = false;
        {
            std::lock_guard<std::mutex> lk(g_state.mu);
            busy = g_state.busy;
        }
        if (!busy && g_active_conns.load() == 0) {
            if (g_shutdown_requested.load()) break;
            if (monotonic_sec() - g_last_activity.load() >= kIdleTimeoutSec) {
                LOGI("Idle timeout (%ds) reached, exiting cleanly.", kIdleTimeoutSec);
                break;
            }
        }
    }
    close(sfd);
    usleep(150 * 1000);
    return 0;
}
