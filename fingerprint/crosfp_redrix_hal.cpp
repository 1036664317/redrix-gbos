// crosfp_redrix_hal.cpp
// Standalone Android 17 IFingerprint (V3) AIDL HAL for Chromebook /dev/cros_fp
// (HP Elite Dragonfly / redrix) without Trusty TEE / IFingerGuard dependency.
//
// Build with Android NDK r28c:
//   x86_64-linux-android35-clang++ -O2 -std=c++20 -Wall -Wextra \
//     crosfp_redrix_hal.cpp -o android.hardware.biometrics.fingerprint-service.redrix \
//     -lbinder_ndk -llog -ldl -pthread

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/log.h>

#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define LOG_TAG "crosfp-redrix"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// ---------------------------------------------------------------------------
// Dynamic libbinder_ndk symbols (present on Android runtime, not in NDK stubs)
// ---------------------------------------------------------------------------
using FnAddService = binder_status_t (*)(AIBinder*, const char*);
using FnSetMaxThreads = bool (*)(uint32_t);
using FnStartThreadPool = void (*)();
using FnJoinThreadPool = void (*)();

static FnAddService g_addService = nullptr;
static FnSetMaxThreads g_setMaxThreads = nullptr;
static FnStartThreadPool g_startThreadPool = nullptr;
static FnJoinThreadPool g_joinThreadPool = nullptr;

static bool load_binder_runtime_syms() {
    void* h = dlopen("libbinder_ndk.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) h = RTLD_DEFAULT;
    g_addService = reinterpret_cast<FnAddService>(dlsym(h, "AServiceManager_addService"));
    g_setMaxThreads = reinterpret_cast<FnSetMaxThreads>(dlsym(h, "ABinderProcess_setThreadPoolMaxThreadCount"));
    g_startThreadPool = reinterpret_cast<FnStartThreadPool>(dlsym(h, "ABinderProcess_startThreadPool"));
    g_joinThreadPool = reinterpret_cast<FnJoinThreadPool>(dlsym(h, "ABinderProcess_joinThreadPool"));
    if (!g_addService || !g_startThreadPool || !g_joinThreadPool) {
        ALOGE("Failed to resolve libbinder_ndk runtime symbols: add=%p start=%p join=%p",
              (void*)g_addService, (void*)g_startThreadPool, (void*)g_joinThreadPool);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// ChromeOS /dev/cros_fp ioctl & EC protocol definitions
// ---------------------------------------------------------------------------
static constexpr const char* kCrosFpDev = "/dev/cros_fp";
static constexpr const char* kDataDir = "/data/vendor/crosfp";
static constexpr const char* kSeedPath = "/data/vendor/crosfp/seed.bin";

#define CROS_EC_DEV_IOC_V2 0xEC

struct cros_ec_command_v2 {
    uint32_t version;
    uint32_t command;
    uint32_t outsize;
    uint32_t insize;
    uint32_t result;
    uint8_t data[0];
};

#define CROS_EC_DEV_IOCXCMD_V2 _IOWR(CROS_EC_DEV_IOC_V2, 0, struct cros_ec_command_v2)
#define CROS_EC_DEV_IOCEVENTMASK_V2 _IO(CROS_EC_DEV_IOC_V2, 2)

static constexpr uint8_t EC_MKBP_EVENT_FINGERPRINT = 5;

static constexpr uint32_t EC_CMD_FP_MODE = 0x0402;
static constexpr uint32_t EC_CMD_FP_INFO = 0x0403;
static constexpr uint32_t EC_CMD_FP_FRAME = 0x0404;
static constexpr uint32_t EC_CMD_FP_TEMPLATE = 0x0405;
static constexpr uint32_t EC_CMD_FP_CONTEXT = 0x0406;
static constexpr uint32_t EC_CMD_FP_SEED = 0x0408;

static constexpr uint32_t FP_MODE_NONE = 0;
static constexpr uint32_t FP_MODE_DEEPSLEEP = (1u << 0);
static constexpr uint32_t FP_MODE_FINGER_DOWN = (1u << 1);
static constexpr uint32_t FP_MODE_FINGER_UP = (1u << 2);
static constexpr uint32_t FP_MODE_ENROLL_SESSION = (1u << 4);
static constexpr uint32_t FP_MODE_ENROLL_IMAGE = (1u << 5);
static constexpr uint32_t FP_MODE_MATCH = (1u << 6);

static constexpr uint32_t EC_MKBP_FP_ENROLL = (1u << 27);
static constexpr uint32_t EC_MKBP_FP_MATCH = (1u << 28);
static constexpr uint32_t EC_MKBP_FP_FINGER_DOWN = (1u << 29);
static constexpr uint32_t EC_MKBP_FP_FINGER_UP = (1u << 30);

static constexpr uint32_t FP_FRAME_INDEX_TEMPLATE = 1;
static constexpr uint32_t FP_FRAME_INDEX_SHIFT = 28;
static constexpr uint32_t FP_TEMPLATE_COMMIT = 0x80000000u;
static constexpr uint32_t FP_MAX_CHUNK = 512;

static inline uint32_t fp_errcode(uint32_t ev) { return ev & 0xfu; }
static inline uint32_t fp_match_idx(uint32_t ev) { return (ev >> 12) & 0xfu; }
static inline uint32_t fp_enroll_progress(uint32_t ev) { return (ev >> 4) & 0xffu; }

struct __attribute__((packed)) ec_response_fp_info_v1 {
    uint32_t vendor_id;
    uint32_t product_id;
    uint32_t model_id;
    uint32_t version;
    uint32_t frame_size;
    uint32_t pixel_format;
    uint16_t width;
    uint16_t height;
    uint16_t bpp;
    uint16_t errors;
    uint32_t template_size;
    uint16_t template_max;
    uint16_t template_valid;
    uint32_t template_dirty;
    uint32_t template_version;
};

struct __attribute__((packed)) ec_response_fp_info_v2_hdr {
    // struct fp_sensor_info (20 bytes)
    uint32_t vendor_id;
    uint32_t product_id;
    uint32_t model_id;
    uint32_t version;
    uint32_t errors;
    // struct fp_template_info (16 bytes)
    uint32_t template_version;
    uint32_t template_size;
    uint16_t template_max;
    uint16_t template_valid;
    uint32_t template_dirty;
};

struct __attribute__((packed)) ec_params_fp_mode {
    uint32_t mode;
};

struct __attribute__((packed)) ec_response_fp_mode {
    uint32_t mode;
};

struct __attribute__((packed)) ec_params_fp_seed {
    uint16_t struct_version;
    uint16_t reserved;
    uint8_t seed[32];
};

struct __attribute__((packed)) ec_params_fp_context_v1 {
    uint8_t action; // 0 = ASYNC, 1 = GET_RESULT
    uint8_t reserved[3];
    uint8_t userid[32];
};

struct __attribute__((packed)) ec_params_fp_frame {
    uint32_t offset;
    uint32_t size;
};

struct __attribute__((packed)) ec_params_fp_template_hdr {
    uint32_t offset;
    uint32_t size;
};

// ---------------------------------------------------------------------------
// Utility helpers
// ---------------------------------------------------------------------------
static int64_t monotonic_ms() {
    struct timespec ts {};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + ts.tv_nsec / 1000000LL;
}

static bool fill_random(void* buf, size_t len) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    uint8_t* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    while (got < len) {
        ssize_t r = read(fd, p + got, len - got);
        if (r <= 0) {
            close(fd);
            return false;
        }
        got += static_cast<size_t>(r);
    }
    close(fd);
    return true;
}

static uint64_t random_u64() {
    uint64_t v = 0;
    if (!fill_random(&v, sizeof(v)) || v == 0) {
        v = static_cast<uint64_t>(monotonic_ms()) ^ 0x5a5a12349876fedcULL;
    }
    return v;
}

static void make_user_context_id(int32_t user_id, uint8_t out[32]) {
    memset(out, 0, 32);
    snprintf(reinterpret_cast<char*>(out), 32, "redrix-gbos-uid-%d", user_id);
}

// ---------------------------------------------------------------------------
// CrosFpDevice: direct /dev/cros_fp driver
// ---------------------------------------------------------------------------
class CrosFpDevice {
public:
    ~CrosFpDevice() { close_dev(); }

    bool open_and_init() {
        std::lock_guard<std::mutex> lk(mu_);
        if (fd_ >= 0) return true;

        mkdir(kDataDir, 0770);

        fd_ = open(kCrosFpDev, O_RDWR | O_CLOEXEC);
        if (fd_ < 0) {
            ALOGE("Failed to open %s: %s", kCrosFpDev, strerror(errno));
            return false;
        }

        unsigned long mask = (1UL << EC_MKBP_EVENT_FINGERPRINT);
        if (ioctl(fd_, CROS_EC_DEV_IOCEVENTMASK_V2, mask) < 0) {
            ALOGW("IOCEVENTMASK_V2 failed: %s (continuing)", strerror(errno));
        }

        // Query FP_INFO (try v2 first for modern CrOS FPMCU like redrix, then v1, then v0)
        uint8_t info_buf[256] {};
        uint32_t vid = 0, pid = 0;
        if (send_cmd_locked(EC_CMD_FP_INFO, 2, nullptr, 0, info_buf, sizeof(info_buf))) {
            ec_response_fp_info_v2_hdr h {};
            memcpy(&h, info_buf, sizeof(h));
            vid = h.vendor_id;
            pid = h.product_id;
            uint32_t t_ver = h.template_version;
            uint32_t t_sz = h.template_size;
            if (t_ver > 100 && t_sz <= 32) std::swap(t_ver, t_sz);
            template_version_ = t_ver ? t_ver : 4;
            template_size_ = t_sz;
            template_max_ = (h.template_max > 0 && h.template_max <= 16) ? h.template_max : 5;
            ALOGI("CrosFP v2 ready: vid=0x%x pid=0x%x tpl_size=%u tpl_max=%u tpl_ver=%u",
                  vid, pid, template_size_, template_max_, template_version_);
        } else if (send_cmd_locked(EC_CMD_FP_INFO, 1, nullptr, 0, info_buf, sizeof(info_buf))) {
            ec_response_fp_info_v1 h {};
            memcpy(&h, info_buf, sizeof(h));
            vid = h.vendor_id;
            pid = h.product_id;
            template_size_ = h.template_size;
            template_max_ = (h.template_max > 0 && h.template_max <= 16) ? h.template_max : 5;
            template_version_ = h.template_version ? h.template_version : 4;
            ALOGI("CrosFP v1 ready: vid=0x%x pid=0x%x tpl_size=%u tpl_max=%u tpl_ver=%u",
                  vid, pid, template_size_, template_max_, template_version_);
        } else if (send_cmd_locked(EC_CMD_FP_INFO, 0, nullptr, 0, info_buf, sizeof(info_buf))) {
            ec_response_fp_info_v1 h {};
            memcpy(&h, info_buf, sizeof(h));
            vid = h.vendor_id;
            pid = h.product_id;
            template_size_ = h.template_size;
            template_max_ = (h.template_max > 0 && h.template_max <= 16) ? h.template_max : 5;
            template_version_ = h.template_version ? h.template_version : 4;
            ALOGI("CrosFP v0 ready: vid=0x%x pid=0x%x tpl_size=%u tpl_max=%u tpl_ver=%u",
                  vid, pid, template_size_, template_max_, template_version_);
        } else {
            ALOGE("EC_CMD_FP_INFO (v2/v1/v0) failed completely");
            close_dev_locked();
            return false;
        }

        // Load or create persistent 32-byte seed and push to FPMCU
        uint8_t seed[32] {};
        if (!load_or_create_seed(seed)) {
            ALOGE("Failed to load/create seed");
            close_dev_locked();
            return false;
        }
        ec_params_fp_seed sp {};
        sp.struct_version = 4; // FP_TEMPLATE_FORMAT_VERSION (v4 works on bloonchipper/redrix)
        memcpy(sp.seed, seed, 32);
        if (!send_cmd_locked(EC_CMD_FP_SEED, 0, &sp, sizeof(sp), nullptr, 0)) {
            if (template_version_ != 4) {
                sp.struct_version = static_cast<uint16_t>(template_version_);
                if (send_cmd_locked(EC_CMD_FP_SEED, 0, &sp, sizeof(sp), nullptr, 0)) {
                    ALOGI("EC_CMD_FP_SEED set (struct_version=%u)", sp.struct_version);
                } else {
                    ALOGW("EC_CMD_FP_SEED returned error (may already be set in this boot)");
                }
            } else {
                ALOGW("EC_CMD_FP_SEED returned error (may already be set in this boot)");
            }
        } else {
            ALOGI("EC_CMD_FP_SEED set (struct_version=4)");
        }

        set_mode_locked(FP_MODE_NONE);
        return true;
    }

    uint32_t template_size() const { return template_size_; }
    uint16_t template_max() const { return template_max_; }
    bool is_open() const { return fd_ >= 0; }

    bool set_mode(uint32_t mode) {
        std::lock_guard<std::mutex> lk(mu_);
        return set_mode_locked(mode);
    }

    bool set_context(int32_t user_id) {
        std::lock_guard<std::mutex> lk(mu_);
        if (fd_ < 0) return false;
        ec_params_fp_context_v1 p {};
        p.action = 0; // ASYNC
        make_user_context_id(user_id, p.userid);
        if (!send_cmd_locked(EC_CMD_FP_CONTEXT, 1, &p, sizeof(p), nullptr, 0)) {
            // Fallback v0 (raw 32-byte userid)
            if (!send_cmd_locked(EC_CMD_FP_CONTEXT, 0, p.userid, 32, nullptr, 0)) {
                ALOGE("EC_CMD_FP_CONTEXT failed for user %d", user_id);
                return false;
            }
            return true;
        }
        // Poll GET_RESULT briefly for v1 async completion (result=16 is EC_RES_IN_PROGRESS)
        for (int i = 0; i < 40; ++i) {
            usleep(15000);
            p.action = 1; // GET_RESULT
            if (send_cmd_locked(EC_CMD_FP_CONTEXT, 1, &p, sizeof(p), nullptr, 0)) {
                return true;
            }
        }
        ALOGW("EC_CMD_FP_CONTEXT v1 GET_RESULT timed out (continuing)");
        return true;
    }

    bool upload_template(const std::vector<uint8_t>& tpl) {
        std::lock_guard<std::mutex> lk(mu_);
        if (fd_ < 0 || tpl.empty()) return false;
        size_t total = tpl.size();
        size_t off = 0;
        while (off < total) {
            size_t chunk = std::min<size_t>(FP_MAX_CHUNK, total - off);
            bool last = (off + chunk == total);
            std::vector<uint8_t> buf(sizeof(ec_params_fp_template_hdr) + chunk);
            auto* hdr = reinterpret_cast<ec_params_fp_template_hdr*>(buf.data());
            hdr->offset = static_cast<uint32_t>(off);
            hdr->size = static_cast<uint32_t>(chunk) | (last ? FP_TEMPLATE_COMMIT : 0u);
            memcpy(buf.data() + sizeof(*hdr), tpl.data() + off, chunk);
            if (!send_cmd_locked(EC_CMD_FP_TEMPLATE, 0, buf.data(), buf.size(), nullptr, 0)) {
                ALOGE("EC_CMD_FP_TEMPLATE failed at off=%zu", off);
                return false;
            }
            off += chunk;
        }
        return true;
    }

    bool download_template(uint32_t slot_idx, std::vector<uint8_t>& out) {
        std::lock_guard<std::mutex> lk(mu_);
        if (fd_ < 0 || template_size_ == 0) return false;
        out.resize(template_size_);
        uint32_t frame_idx = FP_FRAME_INDEX_TEMPLATE + slot_idx;
        uint32_t off = 0;
        while (off < template_size_) {
            uint32_t chunk = std::min<uint32_t>(FP_MAX_CHUNK, template_size_ - off);
            ec_params_fp_frame req {};
            req.offset = (frame_idx << FP_FRAME_INDEX_SHIFT) | off;
            req.size = chunk;
            if (!send_cmd_locked(EC_CMD_FP_FRAME, 0, &req, sizeof(req), out.data() + off, chunk)) {
                ALOGE("EC_CMD_FP_FRAME(slot=%u) failed at off=%u", slot_idx, off);
                return false;
            }
            off += chunk;
        }
        return true;
    }

    // Drain any stale events before arming a new mode
    void drain_events() {
        if (fd_ < 0) return;
        struct pollfd pfd { fd_, POLLIN, 0 };
        uint8_t buf[64];
        while (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
            if (read(fd_, buf, sizeof(buf)) <= 0) break;
        }
    }

    // Wait up to timeout_ms for a fingerprint MKBP event.
    // Returns: 1 = got event, 0 = timeout, -1 = error.
    int wait_fp_event(int timeout_ms, uint32_t& out_ev) {
        if (fd_ < 0) return -1;
        struct pollfd pfd { fd_, POLLIN, 0 };
        int r = poll(&pfd, 1, timeout_ms);
        if (r <= 0) return r;
        if (!(pfd.revents & POLLIN)) return 0;

        uint8_t buf[64] {};
        ssize_t n = read(fd_, buf, sizeof(buf));
        if (n < 5) return 0;
        if (buf[0] != EC_MKBP_EVENT_FINGERPRINT) return 0;
        memcpy(&out_ev, buf + 1, sizeof(uint32_t));
        return 1;
    }

private:
    void close_dev() {
        std::lock_guard<std::mutex> lk(mu_);
        close_dev_locked();
    }

    void close_dev_locked() {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
    }

    bool set_mode_locked(uint32_t mode) {
        if (fd_ < 0) return false;
        ec_params_fp_mode req { mode };
        ec_response_fp_mode resp {};
        bool ok = send_cmd_locked(EC_CMD_FP_MODE, 0, &req, sizeof(req), &resp, sizeof(resp));
        if (!ok) {
            ALOGE("EC_CMD_FP_MODE(0x%x) failed", mode);
        }
        return ok;
    }

    bool send_cmd_locked(uint32_t cmd, uint32_t ver,
                         const void* out, size_t outsize,
                         void* in, size_t insize) {
        if (fd_ < 0) return false;
        size_t payload = std::max(outsize, insize);
        std::vector<uint8_t> raw(sizeof(cros_ec_command_v2) + payload, 0);
        auto* c = reinterpret_cast<cros_ec_command_v2*>(raw.data());
        c->version = ver;
        c->command = cmd;
        c->outsize = static_cast<uint32_t>(outsize);
        c->insize = static_cast<uint32_t>(insize);
        if (out && outsize > 0) memcpy(c->data, out, outsize);

        int r = ioctl(fd_, CROS_EC_DEV_IOCXCMD_V2, c);
        if (r < 0) {
            ALOGE("ioctl(cmd=0x%x v%u) errno=%d (%s)", cmd, ver, errno, strerror(errno));
            return false;
        }
        if (c->result != 0) {
            if (c->result != 16) { // 16 = EC_RES_IN_PROGRESS (expected during async FP_CONTEXT)
                ALOGW("EC cmd 0x%x v%u result=%u", cmd, ver, c->result);
            }
            return false;
        }
        if (in && insize > 0) memcpy(in, c->data, insize);
        return true;
    }

    static bool load_or_create_seed(uint8_t seed[32]) {
        int fd = open(kSeedPath, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t n = read(fd, seed, 32);
            close(fd);
            if (n == 32) return true;
        }
        if (!fill_random(seed, 32)) return false;
        fd = open(kSeedPath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) {
            ALOGE("Cannot write %s: %s", kSeedPath, strerror(errno));
            return false;
        }
        ssize_t w = write(fd, seed, 32);
        close(fd);
        return w == 32;
    }

    std::mutex mu_;
    int fd_ = -1;
    uint32_t template_size_ = 0;
    uint16_t template_max_ = 5;
    uint32_t template_version_ = 4;
};

static CrosFpDevice g_fp;

// ---------------------------------------------------------------------------
// Template storage on disk (/data/vendor/crosfp/u<uid>_<eid>.bin)
// ---------------------------------------------------------------------------
struct StoredTemplate {
    int32_t enrollment_id;
    std::vector<uint8_t> data;
};

static std::string tpl_path(int32_t uid, int32_t eid) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%s/u%d_%d.bin", kDataDir, uid, eid);
    return std::string(buf);
}

static std::vector<StoredTemplate> load_user_templates(int32_t uid) {
    std::vector<StoredTemplate> out;
    DIR* d = opendir(kDataDir);
    if (!d) return out;
    char prefix[32];
    snprintf(prefix, sizeof(prefix), "u%d_", uid);
    size_t plen = strlen(prefix);
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (strncmp(ent->d_name, prefix, plen) != 0) continue;
        const char* dot = strstr(ent->d_name + plen, ".bin");
        if (!dot || dot[4] != '\0') continue;
        int32_t eid = atoi(ent->d_name + plen);
        if (eid <= 0) continue;
        std::string p = std::string(kDataDir) + "/" + ent->d_name;
        int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        struct stat st {};
        if (fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < 1024 * 1024) {
            std::vector<uint8_t> data(static_cast<size_t>(st.st_size));
            if (read(fd, data.data(), data.size()) == st.st_size) {
                out.push_back({eid, std::move(data)});
            }
        }
        close(fd);
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const StoredTemplate& a, const StoredTemplate& b) {
        return a.enrollment_id < b.enrollment_id;
    });
    return out;
}

static bool save_user_template(int32_t uid, int32_t eid, const std::vector<uint8_t>& data) {
    mkdir(kDataDir, 0770);
    std::string p = tpl_path(uid, eid);
    int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        ALOGE("save_user_template open(%s) failed: %s", p.c_str(), strerror(errno));
        return false;
    }
    ssize_t w = write(fd, data.data(), data.size());
    close(fd);
    return w == static_cast<ssize_t>(data.size());
}

static bool delete_user_template(int32_t uid, int32_t eid) {
    return unlink(tpl_path(uid, eid).c_str()) == 0;
}

// ---------------------------------------------------------------------------
// AIDL Parcel helpers (IFingerprint V3 / ISession V3 / ISessionCallback V3)
// ---------------------------------------------------------------------------
static constexpr const char* kDescIFingerprint = "android.hardware.biometrics.fingerprint.IFingerprint";
static constexpr const char* kDescISession = "android.hardware.biometrics.fingerprint.ISession";
static constexpr const char* kDescISessionCallback = "android.hardware.biometrics.fingerprint.ISessionCallback";
static constexpr const char* kDescICancellationSignal = "android.hardware.biometrics.common.ICancellationSignal";

static constexpr int32_t kFpInterfaceVersion = 3;
static constexpr const char* kFpInterfaceHash = "637371b53fb7faf9bd43aa51b72c23852d6e6d96";
static constexpr int32_t kCommonInterfaceVersion = 3;
static constexpr const char* kCommonInterfaceHash = "a9ebb97f5abea1dc6800b69d821ef61944e80e65";

static constexpr transaction_code_t kTxGetInterfaceVersion = FIRST_CALL_TRANSACTION + 16777214;
static constexpr transaction_code_t kTxGetInterfaceHash = FIRST_CALL_TRANSACTION + 16777213;

// ISessionCallback transaction codes (V3)
static constexpr transaction_code_t kCbOnChallengeGenerated = FIRST_CALL_TRANSACTION + 0;
static constexpr transaction_code_t kCbOnChallengeRevoked = FIRST_CALL_TRANSACTION + 1;
static constexpr transaction_code_t kCbOnAcquired = FIRST_CALL_TRANSACTION + 2;
static constexpr transaction_code_t kCbOnError = FIRST_CALL_TRANSACTION + 3;
static constexpr transaction_code_t kCbOnEnrollmentProgress = FIRST_CALL_TRANSACTION + 4;
static constexpr transaction_code_t kCbOnAuthSucceeded = FIRST_CALL_TRANSACTION + 5;
static constexpr transaction_code_t kCbOnAuthFailed = FIRST_CALL_TRANSACTION + 6;
static constexpr transaction_code_t kCbOnLockoutCleared = FIRST_CALL_TRANSACTION + 9;
static constexpr transaction_code_t kCbOnInteractionDetected = FIRST_CALL_TRANSACTION + 10;
static constexpr transaction_code_t kCbOnEnrollmentsEnumerated = FIRST_CALL_TRANSACTION + 11;
static constexpr transaction_code_t kCbOnEnrollmentsRemoved = FIRST_CALL_TRANSACTION + 12;
static constexpr transaction_code_t kCbOnAuthenticatorIdRetrieved = FIRST_CALL_TRANSACTION + 13;
static constexpr transaction_code_t kCbOnAuthenticatorIdInvalidated = FIRST_CALL_TRANSACTION + 14;
static constexpr transaction_code_t kCbOnSessionClosed = FIRST_CALL_TRANSACTION + 15;

// AcquiredInfo enum
static constexpr int8_t ACQ_GOOD = 1;
static constexpr int8_t ACQ_PARTIAL = 2;
static constexpr int8_t ACQ_INSUFFICIENT = 3;
static constexpr int8_t ACQ_START = 8;
static constexpr int8_t ACQ_IMMOBILE = 11;

// Error enum
static constexpr int8_t ERR_HW_UNAVAILABLE = 1;
static constexpr int8_t ERR_UNABLE_TO_PROCESS = 2;
static constexpr int8_t ERR_NO_SPACE = 4;
static constexpr int8_t ERR_CANCELED = 5;

struct ParcelScope {
    AParcel* p;
    int32_t start;
    explicit ParcelScope(AParcel* parcel) : p(parcel) {
        start = AParcel_getDataPosition(p);
        AParcel_writeInt32(p, 0);
    }
    ~ParcelScope() {
        int32_t end = AParcel_getDataPosition(p);
        AParcel_setDataPosition(p, start);
        AParcel_writeInt32(p, end - start);
        AParcel_setDataPosition(p, end);
    }
};

static void write_status_ok(AParcel* out) {
    AParcel_writeInt32(out, 0); // EX_NONE
}

static void write_common_props(AParcel* out) {
    AParcel_writeInt32(out, 1); // non-null
    ParcelScope sc(out);
    AParcel_writeInt32(out, 0); // sensorId = 0
    AParcel_writeByte(out, 1);  // SensorStrength::WEAK (works with software KeyMint/Gatekeeper)
    AParcel_writeInt32(out, static_cast<int32_t>(g_fp.template_max())); // maxEnrollmentsPerUser
    AParcel_writeInt32(out, 0); // componentInfo = empty array
}

static void write_sensor_location(AParcel* out) {
    AParcel_writeInt32(out, 1); // non-null
    ParcelScope sc(out);
    AParcel_writeString(out, "", 0); // display
    AParcel_writeInt32(out, 0);      // sensorLocationX
    AParcel_writeInt32(out, 0);      // sensorLocationY
    AParcel_writeInt32(out, 0);      // sensorRadius
}

static void write_sensor_props(AParcel* out) {
    AParcel_writeInt32(out, 1); // non-null
    ParcelScope sc(out);
    write_common_props(out);
    AParcel_writeByte(out, 4);  // FingerprintSensorType::POWER_BUTTON
    AParcel_writeInt32(out, 1); // sensorLocations.size = 1
    write_sensor_location(out);
    AParcel_writeBool(out, false); // supportsNavigationGestures
    AParcel_writeBool(out, false); // supportsDetectInteraction
    AParcel_writeBool(out, false); // halHandlesDisplayTouches
    AParcel_writeBool(out, false); // halControlsIllumination
    AParcel_writeInt32(out, 0);    // touchDetectionParameters = null
}

struct HatData {
    int64_t challenge = 0;
    int64_t user_id = 0;
    int64_t authenticator_id = 0;
    int32_t authenticator_type = 2; // FINGERPRINT
    int64_t timestamp_ms = 0;
    uint8_t mac[32] {};
};

static bool read_hat(const AParcel* in, HatData& hat) {
    int32_t non_null = 0;
    if (AParcel_readInt32(in, &non_null) != STATUS_OK || non_null == 0) return false;
    int32_t start = AParcel_getDataPosition(in);
    int32_t size = 0;
    if (AParcel_readInt32(in, &size) != STATUS_OK || size < 4) return false;
    AParcel_readInt64(in, &hat.challenge);
    AParcel_readInt64(in, &hat.user_id);
    AParcel_readInt64(in, &hat.authenticator_id);
    AParcel_readInt32(in, &hat.authenticator_type);
    AParcel_setDataPosition(in, start + size);
    return true;
}

static void write_hat(AParcel* out, const HatData& hat) {
    AParcel_writeInt32(out, 1); // non-null HardwareAuthToken
    ParcelScope sc(out);
    AParcel_writeInt64(out, hat.challenge);
    AParcel_writeInt64(out, hat.user_id);
    AParcel_writeInt64(out, hat.authenticator_id);
    AParcel_writeInt32(out, hat.authenticator_type);
    // Timestamp parcelable
    AParcel_writeInt32(out, 1); // non-null Timestamp
    {
        ParcelScope ts_sc(out);
        AParcel_writeInt64(out, hat.timestamp_ms);
    }
    AParcel_writeByteArray(out, reinterpret_cast<const int8_t*>(hat.mac), 32);
}

// ---------------------------------------------------------------------------
// ISessionCallback client helper
// ---------------------------------------------------------------------------
static AIBinder_Class* g_cbClass = nullptr;

class CallbackProxy {
public:
    explicit CallbackProxy(AIBinder* cb) : cb_(cb) {
        if (cb_) {
            AIBinder_incStrong(cb_);
            if (g_cbClass) AIBinder_associateClass(cb_, g_cbClass);
        }
    }
    ~CallbackProxy() {
        if (cb_) AIBinder_decStrong(cb_);
    }

    void onChallengeGenerated(int64_t ch) {
        send([&](AParcel* in) { AParcel_writeInt64(in, ch); }, kCbOnChallengeGenerated);
    }
    void onChallengeRevoked(int64_t ch) {
        send([&](AParcel* in) { AParcel_writeInt64(in, ch); }, kCbOnChallengeRevoked);
    }
    void onAcquired(int8_t info, int32_t vendor_code = 0) {
        send([&](AParcel* in) {
            AParcel_writeByte(in, info);
            AParcel_writeInt32(in, vendor_code);
        }, kCbOnAcquired);
    }
    void onError(int8_t err, int32_t vendor_code = 0) {
        send([&](AParcel* in) {
            AParcel_writeByte(in, err);
            AParcel_writeInt32(in, vendor_code);
        }, kCbOnError);
    }
    void onEnrollmentProgress(int32_t eid, int32_t remaining) {
        send([&](AParcel* in) {
            AParcel_writeInt32(in, eid);
            AParcel_writeInt32(in, remaining);
        }, kCbOnEnrollmentProgress);
    }
    void onAuthSucceeded(int32_t eid, const HatData& hat) {
        send([&](AParcel* in) {
            AParcel_writeInt32(in, eid);
            write_hat(in, hat);
        }, kCbOnAuthSucceeded);
    }
    void onAuthFailed() {
        send([](AParcel*) {}, kCbOnAuthFailed);
    }
    void onLockoutCleared() {
        send([](AParcel*) {}, kCbOnLockoutCleared);
    }
    void onEnrollmentsEnumerated(const std::vector<int32_t>& ids) {
        send([&](AParcel* in) {
            AParcel_writeInt32Array(in, ids.empty() ? nullptr : ids.data(),
                                    static_cast<int32_t>(ids.size()));
        }, kCbOnEnrollmentsEnumerated);
    }
    void onEnrollmentsRemoved(const std::vector<int32_t>& ids) {
        send([&](AParcel* in) {
            AParcel_writeInt32Array(in, ids.empty() ? nullptr : ids.data(),
                                    static_cast<int32_t>(ids.size()));
        }, kCbOnEnrollmentsRemoved);
    }
    void onAuthenticatorIdRetrieved(int64_t id) {
        send([&](AParcel* in) { AParcel_writeInt64(in, id); }, kCbOnAuthenticatorIdRetrieved);
    }
    void onAuthenticatorIdInvalidated(int64_t id) {
        send([&](AParcel* in) { AParcel_writeInt64(in, id); }, kCbOnAuthenticatorIdInvalidated);
    }
    void onSessionClosed() {
        send([](AParcel*) {}, kCbOnSessionClosed);
    }

private:
    template <typename Fn>
    void send(Fn&& fill, transaction_code_t code) {
        if (!cb_) return;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(cb_, &in) != STATUS_OK) return;
        fill(in);
        binder_status_t st = AIBinder_transact(cb_, code, &in, &out, 0);
        if (st != STATUS_OK) {
            ALOGW("ISessionCallback tx %u failed: %d", code, st);
        }
        if (out) AParcel_delete(out);
    }

    AIBinder* cb_;
};

// ---------------------------------------------------------------------------
// ICancellationSignal Binder class
// ---------------------------------------------------------------------------
static AIBinder_Class* g_cancelClass = nullptr;

struct CancelObj {
    std::shared_ptr<std::atomic<bool>> flag;
};

static void* cancel_onCreate(void* args) { return args; }
static void cancel_onDestroy(void* userData) { delete static_cast<CancelObj*>(userData); }
static binder_status_t cancel_onTransact(AIBinder* binder, transaction_code_t code,
                                         const AParcel*, AParcel* out) {
    auto* obj = static_cast<CancelObj*>(AIBinder_getUserData(binder));
    if (code == FIRST_CALL_TRANSACTION + 0) { // cancel()
        if (obj && obj->flag) {
            obj->flag->store(true);
            g_fp.set_mode(FP_MODE_NONE);
        }
        return STATUS_OK;
    }
    if (code == kTxGetInterfaceVersion) {
        write_status_ok(out);
        AParcel_writeInt32(out, kCommonInterfaceVersion);
        return STATUS_OK;
    }
    if (code == kTxGetInterfaceHash) {
        write_status_ok(out);
        AParcel_writeString(out, kCommonInterfaceHash, static_cast<int32_t>(strlen(kCommonInterfaceHash)));
        return STATUS_OK;
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static AIBinder* make_cancel_binder(const std::shared_ptr<std::atomic<bool>>& flag) {
    auto* obj = new CancelObj { flag };
    return AIBinder_new(g_cancelClass, obj);
}

// ---------------------------------------------------------------------------
// ISession Binder class
// ---------------------------------------------------------------------------
static AIBinder_Class* g_sessionClass = nullptr;

class SessionObj {
public:
    SessionObj(int32_t sensor_id, int32_t user_id, AIBinder* cb)
        : sensor_id_(sensor_id), user_id_(user_id), cb_(cb) {
        auth_id_ = static_cast<int64_t>(random_u64() & 0x7fffffffffffffffULL);
        sync_templates_to_mcu();
        cb_thread_ = std::thread([this]() { cb_loop(); });
    }

    ~SessionObj() {
        stop_worker();
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            cb_stop_ = true;
        }
        cb_cv_.notify_all();
        if (cb_thread_.joinable()) cb_thread_.join();
    }

    void post_cb(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            if (cb_stop_) return;
            cb_q_.push_back(std::move(fn));
        }
        cb_cv_.notify_one();
    }

    void sync_templates_to_mcu() {
        std::lock_guard<std::mutex> lk(tpl_mu_);
        templates_ = load_user_templates(user_id_);
        if (!g_fp.open_and_init()) return;
        g_fp.set_mode(FP_MODE_NONE);
        g_fp.set_context(user_id_);
        for (const auto& t : templates_) {
            if (!g_fp.upload_template(t.data)) {
                ALOGW("Failed to upload template eid=%d", t.enrollment_id);
            }
        }
        ALOGI("Synced %zu template(s) for user %d to CrosFP", templates_.size(), user_id_);
    }

    void generateChallenge() {
        int64_t ch = static_cast<int64_t>(random_u64() & 0x7fffffffffffffffULL);
        ALOGI("generateChallenge -> %lld", static_cast<long long>(ch));
        post_cb([this, ch]() { cb_.onChallengeGenerated(ch); });
    }

    void revokeChallenge(int64_t ch) {
        ALOGI("revokeChallenge(%lld)", static_cast<long long>(ch));
        post_cb([this, ch]() { cb_.onChallengeRevoked(ch); });
    }

    void enumerateEnrollments() {
        std::vector<int32_t> ids;
        {
            std::lock_guard<std::mutex> lk(tpl_mu_);
            templates_ = load_user_templates(user_id_);
            for (const auto& t : templates_) ids.push_back(t.enrollment_id);
        }
        ALOGI("enumerateEnrollments -> %zu", ids.size());
        post_cb([this, ids]() { cb_.onEnrollmentsEnumerated(ids); });
    }

    void removeEnrollments(const std::vector<int32_t>& ids) {
        stop_worker();
        for (int32_t id : ids) {
            delete_user_template(user_id_, id);
        }
        sync_templates_to_mcu();
        ALOGI("removeEnrollments(%zu)", ids.size());
        post_cb([this, ids]() { cb_.onEnrollmentsRemoved(ids); });
    }

    void getAuthenticatorId() {
        std::lock_guard<std::mutex> lk(tpl_mu_);
        int64_t id = templates_.empty() ? 0 : auth_id_;
        post_cb([this, id]() { cb_.onAuthenticatorIdRetrieved(id); });
    }

    void invalidateAuthenticatorId() {
        auth_id_ = static_cast<int64_t>(random_u64() & 0x7fffffffffffffffULL);
        int64_t id = auth_id_;
        post_cb([this, id]() { cb_.onAuthenticatorIdInvalidated(id); });
    }

    void resetLockout() {
        post_cb([this]() { cb_.onLockoutCleared(); });
    }

    void closeSession() {
        stop_worker();
        post_cb([this]() { cb_.onSessionClosed(); });
    }

    AIBinder* startEnroll(const HatData& hat) {
        stop_worker();
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        active_cancel_ = cancel;
        int64_t hat_uid = hat.user_id;

        worker_ = std::thread([this, cancel, hat_uid]() {
            (void)hat_uid;
            if (!g_fp.open_and_init()) {
                cb_.onError(ERR_HW_UNAVAILABLE);
                return;
            }
            int32_t new_eid = 1;
            {
                std::lock_guard<std::mutex> lk(tpl_mu_);
                if (templates_.size() >= g_fp.template_max()) {
                    cb_.onError(ERR_NO_SPACE);
                    return;
                }
                for (const auto& t : templates_) {
                    if (t.enrollment_id >= new_eid) new_eid = t.enrollment_id + 1;
                }
            }

            ALOGI("Enroll started: user=%d new_eid=%d", user_id_, new_eid);
            g_fp.drain_events();
            if (!g_fp.set_mode(FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE)) {
                cb_.onError(ERR_HW_UNAVAILABLE);
                return;
            }

            bool waiting_lift = false;
            while (!cancel->load()) {
                uint32_t ev = 0;
                int r = g_fp.wait_fp_event(250, ev);
                if (r < 0) {
                    cb_.onError(ERR_HW_UNAVAILABLE);
                    break;
                }
                if (r == 0) continue;

                ALOGI("Enroll event: 0x%08x", ev);
                if (waiting_lift) {
                    if (ev & EC_MKBP_FP_FINGER_UP) {
                        waiting_lift = false;
                        g_fp.set_mode(FP_MODE_ENROLL_SESSION | FP_MODE_ENROLL_IMAGE);
                    }
                    continue;
                }

                if (ev & EC_MKBP_FP_ENROLL) {
                    uint32_t err = fp_errcode(ev);
                    uint32_t pct = fp_enroll_progress(ev);
                    ALOGI("Enroll progress: pct=%u err=%u", pct, err);
                    if (err == 1) {
                        cb_.onAcquired(ACQ_INSUFFICIENT);
                    } else if (err == 2) {
                        cb_.onAcquired(ACQ_IMMOBILE);
                    } else if (err == 2) {
                        cb_.onAcquired(ACQ_PARTIAL);
                    } else {
                        cb_.onAcquired(ACQ_GOOD);
                    }

                    if (pct >= 100) {
                        uint32_t new_slot = 0;
                        {
                            std::lock_guard<std::mutex> lk(tpl_mu_);
                            new_slot = static_cast<uint32_t>(templates_.size());
                        }
                        std::vector<uint8_t> tpl;
                        if (g_fp.download_template(new_slot, tpl) && save_user_template(user_id_, new_eid, tpl)) {
                            {
                                std::lock_guard<std::mutex> lk(tpl_mu_);
                                templates_.push_back({new_eid, std::move(tpl)});
                            }
                            g_fp.set_mode(FP_MODE_NONE);
                            ALOGI("Enroll complete: eid=%d slot=%u", new_eid, new_slot);
                            cb_.onEnrollmentProgress(new_eid, 0);
                        } else {
                            g_fp.set_mode(FP_MODE_NONE);
                            cb_.onError(ERR_UNABLE_TO_PROCESS);
                        }
                        return;
                    } else {
                        int32_t rem = static_cast<int32_t>((100 - pct + 19) / 20);
                        if (rem < 1) rem = 1;
                        cb_.onEnrollmentProgress(new_eid, rem);
                        waiting_lift = true;
                        g_fp.set_mode(FP_MODE_ENROLL_SESSION | FP_MODE_FINGER_UP);
                    }
                }
            }

            g_fp.set_mode(FP_MODE_NONE);
            if (cancel->load()) {
                cb_.onError(ERR_CANCELED);
            }
        });

        return make_cancel_binder(cancel);
    }

    AIBinder* startAuthenticate(int64_t operation_id) {
        stop_worker();
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        active_cancel_ = cancel;

        worker_ = std::thread([this, cancel, operation_id]() {
            if (!g_fp.open_and_init()) {
                cb_.onError(ERR_HW_UNAVAILABLE);
                return;
            }
            {
                std::lock_guard<std::mutex> lk(tpl_mu_);
                if (templates_.empty()) {
                    ALOGW("Authenticate called with 0 templates");
                }
            }

            ALOGI("Authenticate started: op=%lld", static_cast<long long>(operation_id));
            g_fp.drain_events();
            if (!g_fp.set_mode(FP_MODE_MATCH)) {
                cb_.onError(ERR_HW_UNAVAILABLE);
                return;
            }

            bool waiting_lift = false;
            while (!cancel->load()) {
                uint32_t ev = 0;
                int r = g_fp.wait_fp_event(250, ev);
                if (r < 0) {
                    cb_.onError(ERR_HW_UNAVAILABLE);
                    break;
                }
                if (r == 0) continue;

                ALOGI("Auth event: 0x%08x", ev);
                if (waiting_lift) {
                    if (ev & EC_MKBP_FP_FINGER_UP) {
                        waiting_lift = false;
                        g_fp.set_mode(FP_MODE_MATCH);
                    }
                    continue;
                }

                if (ev & EC_MKBP_FP_MATCH) {
                    uint32_t err = fp_errcode(ev);
                    uint32_t idx = fp_match_idx(ev);
                    ALOGI("Match result: err=%u idx=%u", err, idx);
                    if (err == 1 || err == 3 || err == 5) {
                        // EC_MKBP_FP_ERR_MATCH_YES (1) / YES_UPDATED (3) / YES_UPDATE_FAILED (5)
                        int32_t matched_eid = 1;
                        {
                            std::lock_guard<std::mutex> lk(tpl_mu_);
                            if (idx < templates_.size()) {
                                matched_eid = templates_[idx].enrollment_id;
                            }
                        }
                        if (err == 3) {
                            std::vector<uint8_t> updated;
                            if (g_fp.download_template(idx, updated)) {
                                save_user_template(user_id_, matched_eid, updated);
                            }
                        }
                        g_fp.set_mode(FP_MODE_NONE);
                        cb_.onAcquired(ACQ_GOOD);
                        HatData hat {};
                        hat.challenge = operation_id;
                        hat.user_id = user_id_;
                        hat.authenticator_id = auth_id_;
                        hat.authenticator_type = 2; // FINGERPRINT
                        hat.timestamp_ms = monotonic_ms();
                        cb_.onAuthSucceeded(matched_eid, hat);
                        return;
                    } else if (err == 2) {
                        cb_.onAcquired(ACQ_INSUFFICIENT);
                    } else if (err == 4) {
                        cb_.onAcquired(ACQ_PARTIAL);
                    } else {
                        cb_.onAuthFailed();
                    }
                    waiting_lift = true;
                    g_fp.set_mode(FP_MODE_FINGER_UP);
                }
            }

            g_fp.set_mode(FP_MODE_NONE);
            if (cancel->load()) {
                cb_.onError(ERR_CANCELED);
            }
        });

        return make_cancel_binder(cancel);
    }

private:
    void cb_loop() {
        while (true) {
            std::function<void()> fn;
            {
                std::unique_lock<std::mutex> lk(cb_mu_);
                cb_cv_.wait(lk, [this]() { return cb_stop_ || !cb_q_.empty(); });
                if (cb_stop_ && cb_q_.empty()) return;
                fn = std::move(cb_q_.front());
                cb_q_.pop_front();
            }
            if (fn) fn();
        }
    }

    void stop_worker() {
        if (active_cancel_) {
            active_cancel_->store(true);
            g_fp.set_mode(FP_MODE_NONE);
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        active_cancel_.reset();
    }

    int32_t sensor_id_;
    int32_t user_id_;
    int64_t auth_id_;
    CallbackProxy cb_;
    std::mutex cb_mu_;
    std::condition_variable cb_cv_;
    std::deque<std::function<void()>> cb_q_;
    bool cb_stop_ = false;
    std::thread cb_thread_;
    std::mutex tpl_mu_;
    std::vector<StoredTemplate> templates_;
    std::shared_ptr<std::atomic<bool>> active_cancel_;
    std::thread worker_;
};

static void* session_onCreate(void* args) { return args; }
static void session_onDestroy(void* userData) { delete static_cast<SessionObj*>(userData); }

static binder_status_t session_onTransact(AIBinder* binder, transaction_code_t code,
                                          const AParcel* in, AParcel* out) {
    auto* s = static_cast<SessionObj*>(AIBinder_getUserData(binder));
    if (!s) return STATUS_BAD_VALUE;

    switch (code) {
        case FIRST_CALL_TRANSACTION + 0: // generateChallenge()
            write_status_ok(out);
            s->generateChallenge();
            return STATUS_OK;

        case FIRST_CALL_TRANSACTION + 1: { // revokeChallenge(long)
            int64_t ch = 0;
            AParcel_readInt64(in, &ch);
            write_status_ok(out);
            s->revokeChallenge(ch);
            return STATUS_OK;
        }

        case FIRST_CALL_TRANSACTION + 2:    // enroll(HardwareAuthToken)
        case FIRST_CALL_TRANSACTION + 15: { // enrollWithContext(HardwareAuthToken, OperationContext)
            HatData hat {};
            read_hat(in, hat);
            AIBinder* c = s->startEnroll(hat);
            write_status_ok(out);
            AParcel_writeStrongBinder(out, c);
            AIBinder_decStrong(c);
            return STATUS_OK;
        }

        case FIRST_CALL_TRANSACTION + 3:    // authenticate(long)
        case FIRST_CALL_TRANSACTION + 14: { // authenticateWithContext(long, OperationContext)
            int64_t op = 0;
            AParcel_readInt64(in, &op);
            AIBinder* c = s->startAuthenticate(op);
            write_status_ok(out);
            AParcel_writeStrongBinder(out, c);
            AIBinder_decStrong(c);
            return STATUS_OK;
        }

        case FIRST_CALL_TRANSACTION + 4:    // detectInteraction()
        case FIRST_CALL_TRANSACTION + 16: { // detectInteractionWithContext(OperationContext)
            auto flag = std::make_shared<std::atomic<bool>>(false);
            AIBinder* c = make_cancel_binder(flag);
            write_status_ok(out);
            AParcel_writeStrongBinder(out, c);
            AIBinder_decStrong(c);
            return STATUS_OK;
        }

        case FIRST_CALL_TRANSACTION + 5: // enumerateEnrollments()
            write_status_ok(out);
            s->enumerateEnrollments();
            return STATUS_OK;

        case FIRST_CALL_TRANSACTION + 6: { // removeEnrollments(int[])
            int32_t len = 0;
            std::vector<int32_t> ids;
            if (AParcel_readInt32(in, &len) == STATUS_OK && len > 0 && len < 64) {
                ids.resize(static_cast<size_t>(len));
                for (int32_t i = 0; i < len; ++i) AParcel_readInt32(in, &ids[i]);
            }
            write_status_ok(out);
            s->removeEnrollments(ids);
            return STATUS_OK;
        }

        case FIRST_CALL_TRANSACTION + 7: // getAuthenticatorId()
            write_status_ok(out);
            s->getAuthenticatorId();
            return STATUS_OK;

        case FIRST_CALL_TRANSACTION + 8: // invalidateAuthenticatorId()
            write_status_ok(out);
            s->invalidateAuthenticatorId();
            return STATUS_OK;

        case FIRST_CALL_TRANSACTION + 9: // resetLockout(HardwareAuthToken)
            write_status_ok(out);
            s->resetLockout();
            return STATUS_OK;

        case FIRST_CALL_TRANSACTION + 10: // close()
            write_status_ok(out);
            s->closeSession();
            return STATUS_OK;

        case FIRST_CALL_TRANSACTION + 11: // onPointerDown
        case FIRST_CALL_TRANSACTION + 12: // onPointerUp
        case FIRST_CALL_TRANSACTION + 13: // onUiReady
        case FIRST_CALL_TRANSACTION + 17: // onPointerDownWithContext
        case FIRST_CALL_TRANSACTION + 18: // onPointerUpWithContext
        case FIRST_CALL_TRANSACTION + 19: // onContextChanged
            write_status_ok(out);
            return STATUS_OK;

        case kTxGetInterfaceVersion:
            write_status_ok(out);
            AParcel_writeInt32(out, kFpInterfaceVersion);
            return STATUS_OK;

        case kTxGetInterfaceHash:
            write_status_ok(out);
            AParcel_writeString(out, kFpInterfaceHash, static_cast<int32_t>(strlen(kFpInterfaceHash)));
            return STATUS_OK;

        default:
            ALOGW("Unknown ISession tx: %u", code);
            return STATUS_UNKNOWN_TRANSACTION;
    }
}

// ---------------------------------------------------------------------------
// IFingerprint Binder class
// ---------------------------------------------------------------------------
static AIBinder_Class* g_fpClass = nullptr;

static void* fp_onCreate(void* args) { return args; }
static void fp_onDestroy(void*) {}

static binder_status_t fp_onTransact(AIBinder*, transaction_code_t code,
                                     const AParcel* in, AParcel* out) {
    if (code == FIRST_CALL_TRANSACTION + 0) { // getSensorProps()
        write_status_ok(out);
        if (g_fp.open_and_init()) {
            AParcel_writeInt32(out, 1); // 1 sensor
            write_sensor_props(out);
        } else {
            ALOGE("getSensorProps: /dev/cros_fp unavailable, returning 0 sensors");
            AParcel_writeInt32(out, 0);
        }
        return STATUS_OK;
    }

    if (code == FIRST_CALL_TRANSACTION + 1) { // createSession(sensorId, userId, cb)
        int32_t sensor_id = 0, user_id = 0;
        AIBinder* cb = nullptr;
        AParcel_readInt32(in, &sensor_id);
        AParcel_readInt32(in, &user_id);
        AParcel_readStrongBinder(in, &cb);
        ALOGI("createSession(sensor=%d, user=%d)", sensor_id, user_id);
        auto* sobj = new SessionObj(sensor_id, user_id, cb);
        if (cb) AIBinder_decStrong(cb);
        AIBinder* sb = AIBinder_new(g_sessionClass, sobj);
        write_status_ok(out);
        AParcel_writeStrongBinder(out, sb);
        AIBinder_decStrong(sb);
        return STATUS_OK;
    }

    if (code == kTxGetInterfaceVersion) {
        write_status_ok(out);
        AParcel_writeInt32(out, kFpInterfaceVersion);
        return STATUS_OK;
    }

    if (code == kTxGetInterfaceHash) {
        write_status_ok(out);
        AParcel_writeString(out, kFpInterfaceHash, static_cast<int32_t>(strlen(kFpInterfaceHash)));
        return STATUS_OK;
    }

    ALOGW("Unknown IFingerprint tx: %u", code);
    return STATUS_UNKNOWN_TRANSACTION;
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main() {
    ALOGI("Starting crosfp-redrix IFingerprint V3 AIDL HAL");

    if (!load_binder_runtime_syms()) {
        return 1;
    }
    if (g_setMaxThreads) {
        g_setMaxThreads(4);
    }

    // Attempt early init (will also retry lazily in getSensorProps if /dev/cros_fp appears later)
    g_fp.open_and_init();

    g_fpClass = AIBinder_Class_define(kDescIFingerprint, fp_onCreate, fp_onDestroy, fp_onTransact);
    g_sessionClass = AIBinder_Class_define(kDescISession, session_onCreate, session_onDestroy, session_onTransact);
    g_cancelClass = AIBinder_Class_define(kDescICancellationSignal, cancel_onCreate, cancel_onDestroy, cancel_onTransact);
    g_cbClass = AIBinder_Class_define(kDescISessionCallback, fp_onCreate, fp_onDestroy,
                                      [](AIBinder*, transaction_code_t, const AParcel*, AParcel*) -> binder_status_t {
                                          return STATUS_UNKNOWN_TRANSACTION;
                                      });

    g_startThreadPool();
    AIBinder* service = AIBinder_new(g_fpClass, nullptr);
    const char* instance = "android.hardware.biometrics.fingerprint.IFingerprint/default";
    binder_status_t st = g_addService(service, instance);
    if (st != STATUS_OK) {
        ALOGE("AServiceManager_addService(%s) failed: %d", instance, st);
        return 1;
    }
    ALOGI("Registered %s successfully", instance);
    g_joinThreadPool();
    return 0;
}

