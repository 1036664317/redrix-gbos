// redrix_ipu6_camd.cpp
// Intel IPU6 ISYS + hi556 SoftISP -> Linux UVC Gadget (g_webcam + dummy_hcd) bridge
// for HP Elite Dragonfly Chromebook (redrix) on Googlebook OS (Android 17).
//
// Build with Android NDK r28c:
//   x86_64-linux-android35-clang++ -O3 -std=c++20 -Wall -Wextra -static-libstdc++ \
//     redrix_ipu6_camd.cpp -o redrix_ipu6_camd -llog -pthread

#include <android/log.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/media.h>
#include <linux/usb/ch9.h>
#include <linux/usb/video.h>
#include <linux/v4l2-mediabus.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#define LOG_TAG "redrix-camd"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// ---------------------------------------------------------------------------
// Linux UVC gadget private ioctl / event definitions (from drivers/usb/gadget/function/uvc.h)
// ---------------------------------------------------------------------------
#define UVC_EVENT_FIRST       (V4L2_EVENT_PRIVATE_START + 0)
#define UVC_EVENT_CONNECT     (V4L2_EVENT_PRIVATE_START + 0)
#define UVC_EVENT_DISCONNECT  (V4L2_EVENT_PRIVATE_START + 1)
#define UVC_EVENT_STREAMON    (V4L2_EVENT_PRIVATE_START + 2)
#define UVC_EVENT_STREAMOFF   (V4L2_EVENT_PRIVATE_START + 3)
#define UVC_EVENT_SETUP       (V4L2_EVENT_PRIVATE_START + 4)
#define UVC_EVENT_DATA        (V4L2_EVENT_PRIVATE_START + 5)
#define UVC_EVENT_LAST        (V4L2_EVENT_PRIVATE_START + 5)

struct uvc_request_data {
    int32_t length;
    uint8_t data[60];
};

struct uvc_event {
    union {
        enum usb_device_speed speed;
        struct usb_ctrlrequest req;
        struct uvc_request_data data;
    };
};

#define UVCIOC_SEND_RESPONSE _IOW('U', 1, struct uvc_request_data)

// ---------------------------------------------------------------------------
// Utility: resolve /dev/<name> from major:minor via /sys/dev/char/<maj>:<min>/uevent
// ---------------------------------------------------------------------------
static std::string devpath_from_majmin(uint32_t maj, uint32_t min) {
    char sys[128];
    snprintf(sys, sizeof(sys), "/sys/dev/char/%u:%u/uevent", maj, min);
    FILE* f = fopen(sys, "r");
    if (!f) return "";
    char line[256];
    std::string out;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "DEVNAME=", 8) == 0) {
            char* nl = strchr(line + 8, '\n');
            if (nl) *nl = '\0';
            out = std::string("/dev/") + (line + 8);
            break;
        }
    }
    fclose(f);
    return out;
}

static inline uint8_t clamp_u8(int v) {
    return v < 0 ? 0 : (v > 255 ? 255 : static_cast<uint8_t>(v));
}

// ---------------------------------------------------------------------------
// SoftISP: Bayer RAW10 (16-bit unpacked) -> YUYV with Gamma LUT + Gray-World AWB
// ---------------------------------------------------------------------------
enum class BayerOrder { BGGR, GBRG, GRBG, RGGB };

class SoftIsp {
public:
    SoftIsp() {
        // Pure sRGB gamma LUT for black-level-subtracted linear 10-bit values (0..959)
        for (int i = 0; i < 1024; ++i) {
            float x = std::clamp(static_cast<float>(i) / 959.0f, 0.0f, 1.0f);
            float g = (x <= 0.0031308f) ? (12.92f * x) : (1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f);
            gamma_lut_[i] = clamp_u8(static_cast<int>(g * 255.0f + 0.5f));
        }
    }

    // Converts src Bayer16 (src_w x src_h, stride src_stride bytes) to YUYV (dst_w x dst_h)
    // Also returns mean luma (0..255) for Auto-Exposure.
    float process_bayer10_to_yuyv(const uint8_t* src, uint32_t src_w, uint32_t src_h,
                                  uint32_t src_stride, BayerOrder order,
                                  uint8_t* dst_yuyv, uint32_t dst_w, uint32_t dst_h) {
        if (src_w < 4 || src_h < 4 || dst_w < 2 || dst_h < 2) return 128.0f;

        // Center-crop source to match destination aspect ratio
        float src_aspect = static_cast<float>(src_w) / static_cast<float>(src_h);
        float dst_aspect = static_cast<float>(dst_w) / static_cast<float>(dst_h);
        uint32_t crop_w = src_w, crop_h = src_h, crop_x = 0, crop_y = 0;
        if (src_aspect > dst_aspect) {
            crop_w = static_cast<uint32_t>(src_h * dst_aspect) & ~1u;
            crop_x = ((src_w - crop_w) / 2) & ~1u;
        } else {
            crop_h = static_cast<uint32_t>(src_w / dst_aspect) & ~1u;
            crop_y = ((src_h - crop_h) / 2) & ~1u;
        }

        // Row/col offsets for R, G1, G2, B inside a 2x2 Bayer cell at even (bx, by)
        int r_dy = 0, r_dx = 0, b_dy = 1, b_dx = 1, g1_dy = 0, g1_dx = 1, g2_dy = 1, g2_dx = 0;
        switch (order) {
            case BayerOrder::RGGB: r_dy=0; r_dx=0; g1_dy=0; g1_dx=1; g2_dy=1; g2_dx=0; b_dy=1; b_dx=1; break;
            case BayerOrder::GRBG: g1_dy=0; g1_dx=0; r_dy=0; r_dx=1; b_dy=1; b_dx=0; g2_dy=1; g2_dx=1; break;
            case BayerOrder::GBRG: g1_dy=0; g1_dx=0; b_dy=0; b_dx=1; r_dy=1; r_dx=0; g2_dy=1; g2_dx=1; break;
            case BayerOrder::BGGR: b_dy=0; b_dx=0; g1_dy=0; g1_dx=1; g2_dy=1; g2_dx=0; r_dy=1; r_dx=1; break;
        }

        const uint32_t stride_u16 = src_stride / 2;
        const auto* s16 = reinterpret_cast<const uint16_t*>(src);

        // Detect bit alignment on first frame (IPU6 RAW10 unpacked may be [9:0] or left-aligned [15:6])
        if (!bit_shift_checked_) {
            uint16_t pmax = 0, pmin = 65535;
            uint64_t psum = 0, pcnt = 0;
            for (uint32_t y = 0; y < src_h; y += 8) {
                const uint16_t* row = s16 + y * stride_u16;
                for (uint32_t x = 0; x < src_w; x += 8) {
                    uint16_t v = row[x];
                    if (v > pmax) pmax = v;
                    if (v < pmin) pmin = v;
                    psum += v;
                    pcnt++;
                }
            }
            if (pmax > 1023) {
                raw_shift_ = 6;
            }
            bit_shift_checked_ = true;
            ALOGI("IPU6 first raw frame stats: %ux%u stride=%u min=%u max=%u avg=%llu shift=%d",
                  src_w, src_h, src_stride, pmin, pmax,
                  static_cast<unsigned long long>(pcnt ? psum / pcnt : 0), raw_shift_);
        }

        const int rshift = raw_shift_;
        const int gr = static_cast<int>(gain_r_ * 256.0f);
        const int gb = static_cast<int>(gain_b_ * 256.0f);
        constexpr int kBlackLevel = 64;

        uint64_t raw_sum_r = 0, raw_sum_g = 0, raw_sum_b = 0, raw_cnt = 0;
        uint64_t sum_y = 0, y_cnt = 0;

        for (uint32_t y = 0; y < dst_h; ++y) {
            uint32_t sy = (crop_y + (y * crop_h) / dst_h) & ~1u;
            if (sy + 1 >= src_h) sy = src_h - 2;
            const uint16_t* row0 = s16 + (sy + 0) * stride_u16;
            const uint16_t* row1 = s16 + (sy + 1) * stride_u16;
            const uint16_t* r_row = (r_dy == 0) ? row0 : row1;
            const uint16_t* b_row = (b_dy == 0) ? row0 : row1;
            const uint16_t* g1_row = (g1_dy == 0) ? row0 : row1;
            const uint16_t* g2_row = (g2_dy == 0) ? row0 : row1;
            uint8_t* out = dst_yuyv + y * dst_w * 2;
            const bool sample_row = ((y & 7) == 0);

            for (uint32_t x = 0; x < dst_w; x += 2) {
                uint32_t sx0 = (crop_x + (x * crop_w) / dst_w) & ~1u;
                uint32_t sx1 = (crop_x + ((x + 1) * crop_w) / dst_w) & ~1u;
                if (sx0 + 1 >= src_w) sx0 = src_w - 2;
                if (sx1 + 1 >= src_w) sx1 = src_w - 2;

                auto sample_rgb = [&](uint32_t sx, bool stats, int& R, int& G, int& B) {
                    int rr = ((r_row[sx + r_dx] >> rshift) & 0x3ff) - kBlackLevel;
                    int gg = ((((g1_row[sx + g1_dx] >> rshift) & 0x3ff) +
                               ((g2_row[sx + g2_dx] >> rshift) & 0x3ff)) >> 1) - kBlackLevel;
                    int bb = ((b_row[sx + b_dx] >> rshift) & 0x3ff) - kBlackLevel;
                    if (rr < 0) rr = 0;
                    if (gg < 0) gg = 0;
                    if (bb < 0) bb = 0;

                    // Accumulate linear pre-gain AWB statistics (exclude clipped/black pixels)
                    if (stats && gg > 12 && gg < 900 && rr < 900 && bb < 900) {
                        raw_sum_r += rr;
                        raw_sum_g += gg;
                        raw_sum_b += bb;
                        raw_cnt++;
                    }

                    // Linear-domain AWB gains
                    int r_wb = (rr * gr) >> 8;
                    int g_wb = gg;
                    int b_wb = (bb * gb) >> 8;

                    // Mild sRGB Color Correction Matrix (each row sums to 256 -> neutral greys preserved)
                    // Removes CMOS green spectral crosstalk for natural skin tones & white balance
                    int rc = (333 * r_wb - 64 * g_wb - 13 * b_wb) >> 8;
                    int gc = (-38 * r_wb + 332 * g_wb - 38 * b_wb) >> 8;
                    int bc = (-13 * r_wb - 64 * g_wb + 333 * b_wb) >> 8;

                    rc = std::clamp(rc, 0, 959);
                    gc = std::clamp(gc, 0, 959);
                    bc = std::clamp(bc, 0, 959);
                    R = gamma_lut_[rc];
                    G = gamma_lut_[gc];
                    B = gamma_lut_[bc];
                };

                int r0, g0, b0, r1, g1, b1;
                sample_rgb(sx0, sample_row && ((x & 15) == 0), r0, g0, b0);
                sample_rgb(sx1, false, r1, g1, b1);

                // BT.601 RGB -> YUYV
                int y0 = ((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8) + 16;
                int y1 = ((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8) + 16;
                int rm = (r0 + r1) >> 1;
                int gm = (g0 + g1) >> 1;
                int bm = (b0 + b1) >> 1;
                int u  = ((-38 * rm - 74 * gm + 112 * bm + 128) >> 8) + 128;
                int v  = ((112 * rm - 94 * gm - 18 * bm + 128) >> 8) + 128;

                out[0] = clamp_u8(y0);
                out[1] = clamp_u8(u);
                out[2] = clamp_u8(y1);
                out[3] = clamp_u8(v);
                out += 4;

                if (sample_row && ((x & 15) == 0)) {
                    sum_y += y0;
                    y_cnt++;
                }
            }
        }

        if (raw_cnt > 32 && raw_sum_r > 0 && raw_sum_b > 0) {
            float avg_r = static_cast<float>(raw_sum_r) / raw_cnt;
            float avg_g = static_cast<float>(raw_sum_g) / raw_cnt;
            float avg_b = static_cast<float>(raw_sum_b) / raw_cnt;
            float target_gr = std::clamp(avg_g / std::max(avg_r, 4.0f), 0.9f, 3.2f);
            float target_gb = std::clamp(avg_g / std::max(avg_b, 4.0f), 0.9f, 3.2f);
            gain_r_ = gain_r_ * 0.85f + target_gr * 0.15f;
            gain_b_ = gain_b_ * 0.85f + target_gb * 0.15f;
        }
        return y_cnt > 0 ? static_cast<float>(sum_y) / y_cnt : 128.0f;
    }

    float gain_r() const { return gain_r_; }
    float gain_b() const { return gain_b_; }

    static void fill_test_pattern(uint8_t* dst_yuyv, uint32_t w, uint32_t h, uint32_t frame_idx) {
        // Animated subtle color bars fallback when IPU6 capture isn't ready
        static const uint8_t bars[8][3] = {
            {235, 128, 128}, {210, 16, 146}, {170, 166, 16}, {145, 54, 34},
            {106, 202, 222}, {81, 90, 240},  {41, 240, 110}, {16, 128, 128}
        };
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t* out = dst_yuyv + y * w * 2;
            for (uint32_t x = 0; x < w; x += 2) {
                uint32_t idx = (((x + frame_idx * 4) * 8) / w) & 7;
                out[0] = bars[idx][0];
                out[1] = bars[idx][1];
                out[2] = bars[idx][0];
                out[3] = bars[idx][2];
                out += 4;
            }
        }
    }

private:
    uint8_t gamma_lut_[1024] {};
    float gain_r_ = 1.75f;
    float gain_b_ = 1.85f;
    bool bit_shift_checked_ = false;
    int raw_shift_ = 0;
};

// ---------------------------------------------------------------------------
// Ipu6Capture: discovers /dev/media0, links hi556 -> CSI2 -> ISYS Capture, streams RAW10
// ---------------------------------------------------------------------------
class Ipu6Capture {
public:
    ~Ipu6Capture() { stop(); }

    bool start() {
        stop();
        if (!discover_and_link()) {
            ALOGW("IPU6 media pipeline discovery failed");
            return false;
        }
        if (!configure_pipeline()) {
            ALOGW("IPU6 pipeline configuration failed");
            stop();
            return false;
        }
        if (!start_v4l2_stream()) {
            ALOGW("IPU6 V4L2 streamon failed");
            stop();
            return false;
        }
        ALOGI("IPU6 capture streaming: %ux%u stride=%u fourcc=0x%08x",
              cap_w_, cap_h_, cap_stride_, cap_fourcc_);
        return true;
    }

    void stop() {
        if (cap_fd_ >= 0) {
            int type = is_mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
            ioctl(cap_fd_, VIDIOC_STREAMOFF, &type);
            for (auto& b : bufs_) {
                if (b.ptr && b.ptr != MAP_FAILED) munmap(b.ptr, b.len);
            }
            bufs_.clear();
            close(cap_fd_);
            cap_fd_ = -1;
        }
        if (sensor_fd_ >= 0) { close(sensor_fd_); sensor_fd_ = -1; }
        if (csi2_fd_ >= 0) { close(csi2_fd_); csi2_fd_ = -1; }
    }

    bool is_running() const { return cap_fd_ >= 0; }
    int fd() const { return cap_fd_; }

    // Dequeues one frame, optionally runs SoftISP into dst_yuyv, re-queues buffer, updates AE.
    bool grab_and_process(SoftIsp& isp, uint8_t* dst_yuyv, uint32_t dst_w, uint32_t dst_h) {
        if (cap_fd_ < 0) return false;
        struct v4l2_buffer buf {};
        struct v4l2_plane planes[1] {};
        buf.type = is_mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        if (is_mplane_) {
            buf.m.planes = planes;
            buf.length = 1;
        }
        if (ioctl(cap_fd_, VIDIOC_DQBUF, &buf) < 0) {
            if (errno != EAGAIN) ALOGW("IPU6 DQBUF failed: %s", strerror(errno));
            return false;
        }

        if (dst_yuyv && buf.index < bufs_.size()) {
            last_luma_ = isp.process_bayer10_to_yuyv(
                static_cast<const uint8_t*>(bufs_[buf.index].ptr),
                cap_w_, cap_h_, cap_stride_, bayer_order_,
                dst_yuyv, dst_w, dst_h);
            update_ae(last_luma_);
        }

        if (ioctl(cap_fd_, VIDIOC_QBUF, &buf) < 0) {
            ALOGW("IPU6 QBUF failed: %s", strerror(errno));
        }
        return true;
    }

    float last_luma() const { return last_luma_; }
    int exp_cur() const { return exp_cur_; }
    int gain_cur() const { return gain_cur_; }

private:
    struct MmapBuf { void* ptr = nullptr; size_t len = 0; };

    bool discover_and_link() {
        int mfd = -1;
        for (int i = 0; i < 4; ++i) {
            char path[32];
            snprintf(path, sizeof(path), "/dev/media%d", i);
            int fd = open(path, O_RDWR | O_CLOEXEC);
            if (fd < 0) continue;
            struct media_device_info info {};
            if (ioctl(fd, MEDIA_IOC_DEVICE_INFO, &info) == 0 &&
                strstr(info.driver, "ipu6") != nullptr) {
                ALOGI("Found IPU6 media device %s (%s)", path, info.model);
                mfd = fd;
                break;
            }
            close(fd);
        }
        if (mfd < 0) return false;

        std::vector<struct media_entity_desc> ents;
        struct media_entity_desc ed {};
        ed.id = MEDIA_ENT_ID_FLAG_NEXT;
        while (ioctl(mfd, MEDIA_IOC_ENUM_ENTITIES, &ed) == 0) {
            ents.push_back(ed);
            ed.id |= MEDIA_ENT_ID_FLAG_NEXT;
        }

        auto find_by_id = [&](uint32_t id) -> const media_entity_desc* {
            for (const auto& e : ents) if (e.id == id) return &e;
            return nullptr;
        };

        // Locate sensor entity (prefer hi556, else any camera sensor)
        const media_entity_desc* sensor = nullptr;
        for (const auto& e : ents) {
            if (strstr(e.name, "hi556") != nullptr || e.type == MEDIA_ENT_T_V4L2_SUBDEV_SENSOR) {
                sensor = &e;
                ALOGI("Found sensor entity id=%u name='%s' dev=%u:%u",
                      e.id, e.name, e.dev.major, e.dev.minor);
                break;
            }
        }
        if (!sensor) { close(mfd); return false; }

        // Enumerate links from sensor -> CSI2
        struct media_links_enum le {};
        std::vector<struct media_pad_desc> pads(sensor->pads);
        std::vector<struct media_link_desc> links(sensor->links);
        le.entity = sensor->id;
        le.pads = pads.data();
        le.links = links.data();
        if (ioctl(mfd, MEDIA_IOC_ENUM_LINKS, &le) < 0) { close(mfd); return false; }

        const media_entity_desc* csi2 = nullptr;
        struct media_link_desc link_s2c {};
        for (uint32_t i = 0; i < sensor->links; ++i) {
            if (links[i].source.entity == sensor->id) {
                const auto* dst = find_by_id(links[i].sink.entity);
                if (dst && strstr(dst->name, "CSI2") != nullptr) {
                    csi2 = dst;
                    link_s2c = links[i];
                    break;
                }
            }
        }
        if (!csi2) { close(mfd); return false; }
        ALOGI("Found CSI2 entity id=%u name='%s' dev=%u:%u",
              csi2->id, csi2->name, csi2->dev.major, csi2->dev.minor);

        // Enumerate links from CSI2 -> ISYS Capture
        std::vector<struct media_pad_desc> cpads(csi2->pads);
        std::vector<struct media_link_desc> clinks(csi2->links);
        struct media_links_enum cle {};
        cle.entity = csi2->id;
        cle.pads = cpads.data();
        cle.links = clinks.data();
        if (ioctl(mfd, MEDIA_IOC_ENUM_LINKS, &cle) < 0) { close(mfd); return false; }

        const media_entity_desc* cap = nullptr;
        struct media_link_desc link_c2v {};
        for (uint32_t i = 0; i < csi2->links; ++i) {
            if (clinks[i].source.entity == csi2->id) {
                const auto* dst = find_by_id(clinks[i].sink.entity);
                if (dst && strstr(dst->name, "Capture") != nullptr) {
                    cap = dst;
                    link_c2v = clinks[i];
                    break;
                }
            }
        }
        if (!cap) { close(mfd); return false; }
        ALOGI("Found Capture entity id=%u name='%s' dev=%u:%u",
              cap->id, cap->name, cap->dev.major, cap->dev.minor);

        // Enable links (skip immutable)
        if (!(link_s2c.flags & MEDIA_LNK_FL_IMMUTABLE)) {
            link_s2c.flags |= MEDIA_LNK_FL_ENABLED;
            if (ioctl(mfd, MEDIA_IOC_SETUP_LINK, &link_s2c) < 0) {
                ALOGW("SETUP_LINK sensor->csi2 failed: %s", strerror(errno));
            }
        }
        if (!(link_c2v.flags & MEDIA_LNK_FL_IMMUTABLE)) {
            link_c2v.flags |= MEDIA_LNK_FL_ENABLED;
            if (ioctl(mfd, MEDIA_IOC_SETUP_LINK, &link_c2v) < 0) {
                ALOGW("SETUP_LINK csi2->cap failed: %s", strerror(errno));
            }
        }

        csi2_sink_pad_ = link_s2c.sink.index;
        csi2_src_pad_ = link_c2v.source.index;
        sensor_dev_ = devpath_from_majmin(sensor->dev.major, sensor->dev.minor);
        csi2_dev_ = devpath_from_majmin(csi2->dev.major, csi2->dev.minor);
        cap_dev_ = devpath_from_majmin(cap->dev.major, cap->dev.minor);
        ALOGI("Resolved devs: sensor=%s csi2=%s cap=%s",
              sensor_dev_.c_str(), csi2_dev_.c_str(), cap_dev_.c_str());

        close(mfd);
        return !sensor_dev_.empty() && !csi2_dev_.empty() && !cap_dev_.empty();
    }

    bool configure_pipeline() {
        sensor_fd_ = open(sensor_dev_.c_str(), O_RDWR | O_CLOEXEC);
        csi2_fd_ = open(csi2_dev_.c_str(), O_RDWR | O_CLOEXEC);
        cap_fd_ = open(cap_dev_.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (sensor_fd_ < 0 || csi2_fd_ < 0 || cap_fd_ < 0) {
            ALOGE("Failed to open IPU6 nodes: sensor=%d csi2=%d cap=%d (%s)",
                  sensor_fd_, csi2_fd_, cap_fd_, strerror(errno));
            return false;
        }

        // Query sensor format (prefer 1296x972 binned mode for fast 30fps SoftISP)
        struct v4l2_subdev_format sfmt {};
        sfmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
        sfmt.pad = 0;
        if (ioctl(sensor_fd_, VIDIOC_SUBDEV_G_FMT, &sfmt) < 0) {
            ALOGE("sensor G_FMT failed: %s", strerror(errno));
            return false;
        }
        sfmt.format.width = 1296;
        sfmt.format.height = 972;
        if (ioctl(sensor_fd_, VIDIOC_SUBDEV_S_FMT, &sfmt) < 0) {
            // Keep whatever active mode sensor supports
            ioctl(sensor_fd_, VIDIOC_SUBDEV_G_FMT, &sfmt);
        }
        ALOGI("Sensor active fmt: %ux%u mbus=0x%04x",
              sfmt.format.width, sfmt.format.height, sfmt.format.code);

        // Propagate to CSI2 sink & source pads
        struct v4l2_subdev_format cfmt = sfmt;
        cfmt.pad = csi2_sink_pad_;
        ioctl(csi2_fd_, VIDIOC_SUBDEV_S_FMT, &cfmt);
        cfmt.pad = csi2_src_pad_;
        ioctl(csi2_fd_, VIDIOC_SUBDEV_S_FMT, &cfmt);

        // Map mbus code -> V4L2 Bayer10 16-bit unpacked pixelformat & BayerOrder
        switch (sfmt.format.code) {
            case MEDIA_BUS_FMT_SRGGB10_1X10:
                cap_fourcc_ = V4L2_PIX_FMT_SRGGB10; bayer_order_ = BayerOrder::RGGB; break;
            case MEDIA_BUS_FMT_SGRBG10_1X10:
                cap_fourcc_ = V4L2_PIX_FMT_SGRBG10; bayer_order_ = BayerOrder::GRBG; break;
            case MEDIA_BUS_FMT_SGBRG10_1X10:
                cap_fourcc_ = V4L2_PIX_FMT_SGBRG10; bayer_order_ = BayerOrder::GBRG; break;
            case MEDIA_BUS_FMT_SBGGR10_1X10:
            default:
                cap_fourcc_ = V4L2_PIX_FMT_SBGGR10; bayer_order_ = BayerOrder::BGGR; break;
        }

        // Query exposure & analogue gain ranges on sensor
        struct v4l2_queryctrl qc {};
        qc.id = V4L2_CID_EXPOSURE;
        if (ioctl(sensor_fd_, VIDIOC_QUERYCTRL, &qc) == 0) {
            exp_min_ = qc.minimum; exp_max_ = qc.maximum; exp_cur_ = (exp_min_ + exp_max_) / 2;
        }
        qc = {};
        qc.id = V4L2_CID_ANALOGUE_GAIN;
        if (ioctl(sensor_fd_, VIDIOC_QUERYCTRL, &qc) == 0) {
            gain_min_ = qc.minimum; gain_max_ = qc.maximum; gain_cur_ = gain_min_ + (gain_max_ - gain_min_) / 4;
        }

        // Configure capture node format
        struct v4l2_capability vcap {};
        if (ioctl(cap_fd_, VIDIOC_QUERYCAP, &vcap) < 0) return false;
        uint32_t caps = (vcap.capabilities & V4L2_CAP_DEVICE_CAPS) ? vcap.device_caps : vcap.capabilities;
        is_mplane_ = (caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) != 0;

        struct v4l2_format vfmt {};
        if (is_mplane_) {
            vfmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            vfmt.fmt.pix_mp.width = sfmt.format.width;
            vfmt.fmt.pix_mp.height = sfmt.format.height;
            vfmt.fmt.pix_mp.pixelformat = cap_fourcc_;
            vfmt.fmt.pix_mp.num_planes = 1;
            if (ioctl(cap_fd_, VIDIOC_S_FMT, &vfmt) < 0) {
                ALOGE("IPU6 S_FMT(mplane) failed: %s", strerror(errno));
                return false;
            }
            cap_w_ = vfmt.fmt.pix_mp.width;
            cap_h_ = vfmt.fmt.pix_mp.height;
            cap_stride_ = vfmt.fmt.pix_mp.plane_fmt[0].bytesperline;
        } else {
            vfmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            vfmt.fmt.pix.width = sfmt.format.width;
            vfmt.fmt.pix.height = sfmt.format.height;
            vfmt.fmt.pix.pixelformat = cap_fourcc_;
            if (ioctl(cap_fd_, VIDIOC_S_FMT, &vfmt) < 0) {
                ALOGE("IPU6 S_FMT failed: %s", strerror(errno));
                return false;
            }
            cap_w_ = vfmt.fmt.pix.width;
            cap_h_ = vfmt.fmt.pix.height;
            cap_stride_ = vfmt.fmt.pix.bytesperline;
        }
        return true;
    }

    bool start_v4l2_stream() {
        int type = is_mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
        struct v4l2_requestbuffers req {};
        req.count = 4;
        req.type = type;
        req.memory = V4L2_MEMORY_MMAP;
        if (ioctl(cap_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
            ALOGE("IPU6 REQBUFS failed: %s", strerror(errno));
            return false;
        }
        bufs_.resize(req.count);
        for (uint32_t i = 0; i < req.count; ++i) {
            struct v4l2_buffer b {};
            struct v4l2_plane planes[1] {};
            b.type = type;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            if (is_mplane_) { b.m.planes = planes; b.length = 1; }
            if (ioctl(cap_fd_, VIDIOC_QUERYBUF, &b) < 0) return false;
            size_t len = is_mplane_ ? planes[0].length : b.length;
            off_t off = is_mplane_ ? planes[0].m.mem_offset : b.m.offset;
            void* ptr = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, cap_fd_, off);
            if (ptr == MAP_FAILED) return false;
            bufs_[i] = {ptr, len};
            if (ioctl(cap_fd_, VIDIOC_QBUF, &b) < 0) return false;
        }
        if (ioctl(cap_fd_, VIDIOC_STREAMON, &type) < 0) {
            ALOGE("IPU6 STREAMON failed: %s", strerror(errno));
            return false;
        }
        return true;
    }

    void update_ae(float luma) {
        if (sensor_fd_ < 0 || (++ae_tick_ & 3) != 0) return;
        float err = 115.0f - luma;
        if (std::fabs(err) < 12.0f) return;
        if (exp_max_ > exp_min_) {
            int step = std::max(1, (exp_max_ - exp_min_) / 25);
            exp_cur_ = std::clamp(exp_cur_ + (err > 0 ? step : -step), exp_min_, exp_max_);
            struct v4l2_control c { V4L2_CID_EXPOSURE, exp_cur_ };
            ioctl(sensor_fd_, VIDIOC_S_CTRL, &c);
        }
        if (gain_max_ > gain_min_ && (exp_cur_ == exp_max_ || exp_cur_ == exp_min_)) {
            int step = std::max(1, (gain_max_ - gain_min_) / 20);
            gain_cur_ = std::clamp(gain_cur_ + (err > 0 ? step : -step), gain_min_, gain_max_);
            struct v4l2_control c { V4L2_CID_ANALOGUE_GAIN, gain_cur_ };
            ioctl(sensor_fd_, VIDIOC_S_CTRL, &c);
        }
    }

    std::string sensor_dev_, csi2_dev_, cap_dev_;
    uint16_t csi2_sink_pad_ = 0, csi2_src_pad_ = 1;
    int sensor_fd_ = -1, csi2_fd_ = -1, cap_fd_ = -1;
    bool is_mplane_ = false;
    uint32_t cap_w_ = 0, cap_h_ = 0, cap_stride_ = 0, cap_fourcc_ = 0;
    BayerOrder bayer_order_ = BayerOrder::GBRG;
    std::vector<MmapBuf> bufs_;
    int exp_min_ = 0, exp_max_ = 0, exp_cur_ = 0;
    int gain_min_ = 0, gain_max_ = 0, gain_cur_ = 0;
    uint32_t ae_tick_ = 0;
    float last_luma_ = 0.0f;
};

// ---------------------------------------------------------------------------
// UvcGadgetBridge: manages g_webcam V4L2 output node + UVC control events
// ---------------------------------------------------------------------------
class UvcGadgetBridge {
public:
    bool open_gadget() {
        for (int i = 0; i < 64; ++i) {
            char path[32];
            snprintf(path, sizeof(path), "/dev/video%d", i);
            int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) continue;
            struct v4l2_capability cap {};
            if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
                uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
                if ((caps & V4L2_CAP_VIDEO_OUTPUT) &&
                    (strstr(reinterpret_cast<const char*>(cap.driver), "uvc") != nullptr ||
                     strstr(reinterpret_cast<const char*>(cap.driver), "webcam") != nullptr ||
                     strstr(reinterpret_cast<const char*>(cap.card), "UVC") != nullptr ||
                     strstr(reinterpret_cast<const char*>(cap.card), "Webcam") != nullptr)) {
                    ALOGI("Opened UVC gadget node %s (driver='%s', card='%s')",
                          path, cap.driver, cap.card);
                    uvc_fd_ = fd;
                    init_uvc_defaults();
                    subscribe_events();
                    return true;
                }
            }
            close(fd);
        }
        return false;
    }

    void run_loop() {
        while (true) {
            struct pollfd pfds[2] {};
            int nfds = 1;
            pfds[0].fd = uvc_fd_;
            // When IPU6 is live, drive frame cadence from IPU6 POLLIN to avoid test-pattern strobing.
            // Only poll UVC POLLOUT directly when falling back to synthetic color bars.
            bool use_ipu6 = streaming_ && ipu6_.is_running();
            pfds[0].events = POLLPRI | ((streaming_ && !use_ipu6) ? POLLOUT : 0);

            if (use_ipu6) {
                pfds[1].fd = ipu6_.fd();
                pfds[1].events = POLLIN;
                nfds = 2;
            }

            int r = poll(pfds, nfds, streaming_ ? 100 : 500);
            if (r < 0) {
                if (errno == EINTR) continue;
                ALOGE("poll error: %s", strerror(errno));
                usleep(100000);
                continue;
            }

            if (pfds[0].revents & POLLPRI) {
                handle_uvc_event();
            }

            if (streaming_ && ipu6_.is_running() && nfds == 2 && (pfds[1].revents & POLLIN)) {
                push_ipu6_frame();
            } else if (streaming_ && !ipu6_.is_running() && (pfds[0].revents & POLLOUT)) {
                push_fallback_frame();
                usleep(33000);
            }
        }
    }

private:
    struct MmapBuf { void* ptr = nullptr; size_t len = 0; };

    static void frame_dims(int frm_idx, uint32_t& w, uint32_t& h) {
        switch (frm_idx) {
            case 1: w = 640;  h = 480;  break;
            case 3: w = 640;  h = 360;  break;
            case 4: w = 1920; h = 1080; break;
            case 5: w = 320;  h = 240;  break;
            case 2:
            default: w = 1280; h = 720; break;
        }
    }

    uint32_t max_payload_size() const {
        if (usb_speed_ >= USB_SPEED_SUPER) return 24576; // 1024 * 3 * (7+1)
        if (usb_speed_ == USB_SPEED_HIGH) return 3072;
        return 1023;
    }

    void init_uvc_defaults() {
        fill_streaming_control(&probe_, 1, 2, 333333); // YUYV 1280x720@30fps
        fill_streaming_control(&commit_, 1, 2, 333333);
    }

    void fill_streaming_control(struct uvc_streaming_control* ctrl, int fmt_idx, int frm_idx, uint32_t interval) {
        (void)fmt_idx;
        memset(ctrl, 0, sizeof(*ctrl));
        if (frm_idx < 1 || frm_idx > 5) frm_idx = 2;
        uint32_t w = 1280, h = 720;
        frame_dims(frm_idx, w, h);
        uint32_t iv = (interval >= 500000) ? 666666 : 333333;
        ctrl->bmHint = 1;
        ctrl->bFormatIndex = 1; // YUYV only
        ctrl->bFrameIndex = static_cast<uint8_t>(frm_idx);
        ctrl->dwFrameInterval = iv;
        ctrl->dwMaxVideoFrameSize = w * h * 2;
        ctrl->dwMaxPayloadTransferSize = max_payload_size();
    }

    void subscribe_events() {
        for (uint32_t ev = UVC_EVENT_FIRST; ev <= UVC_EVENT_LAST; ++ev) {
            struct v4l2_event_subscription sub {};
            sub.type = ev;
            ioctl(uvc_fd_, VIDIOC_SUBSCRIBE_EVENT, &sub);
        }
    }

    void handle_uvc_event() {
        struct v4l2_event v4l2_ev {};
        if (ioctl(uvc_fd_, VIDIOC_DQEVENT, &v4l2_ev) < 0) return;
        const auto* uev = reinterpret_cast<const struct uvc_event*>(&v4l2_ev.u.data);

        switch (v4l2_ev.type) {
            case UVC_EVENT_CONNECT:
                usb_speed_ = uev->speed;
                ALOGI("UVC_EVENT_CONNECT speed=%d max_payload=%u",
                      static_cast<int>(usb_speed_), max_payload_size());
                init_uvc_defaults();
                break;
            case UVC_EVENT_DISCONNECT:
                ALOGI("UVC_EVENT_DISCONNECT");
                stop_streaming();
                break;
            case UVC_EVENT_SETUP:
                handle_setup(&uev->req);
                break;
            case UVC_EVENT_DATA:
                handle_data(&uev->data);
                break;
            case UVC_EVENT_STREAMON:
                ALOGI("UVC_EVENT_STREAMON (%ux%u @ %u)", out_w_, out_h_, out_interval_);
                start_streaming();
                break;
            case UVC_EVENT_STREAMOFF:
                ALOGI("UVC_EVENT_STREAMOFF");
                stop_streaming();
                break;
            default:
                break;
        }
    }

    void handle_setup(const struct usb_ctrlrequest* ctrl) {
        struct uvc_request_data resp {};
        uint8_t req = ctrl->bRequest;
        uint8_t cs = ctrl->wValue >> 8;
        uint8_t intf = ctrl->wIndex & 0xff;
        uint8_t unit = ctrl->wIndex >> 8;
        uint16_t len = ctrl->wLength;

        if ((ctrl->bRequestType & USB_TYPE_MASK) != USB_TYPE_CLASS) {
            resp.length = -EL2HLT;
            ioctl(uvc_fd_, UVCIOC_SEND_RESPONSE, &resp);
            return;
        }

        if (intf == 1 && (cs == UVC_VS_PROBE_CONTROL || cs == UVC_VS_COMMIT_CONTROL)) {
            pending_intf_ = intf;
            pending_cs_ = cs;
            if (req == UVC_SET_CUR) {
                resp.length = std::min<int32_t>(len, sizeof(struct uvc_streaming_control));
                ioctl(uvc_fd_, UVCIOC_SEND_RESPONSE, &resp);
                return;
            }
            struct uvc_streaming_control sc {};
            if (req == UVC_GET_CUR) sc = (cs == UVC_VS_PROBE_CONTROL) ? probe_ : commit_;
            else if (req == UVC_GET_MIN) fill_streaming_control(&sc, 1, 5, 333333);
            else if (req == UVC_GET_MAX) fill_streaming_control(&sc, 1, 4, 666666);
            else if (req == UVC_GET_DEF) fill_streaming_control(&sc, 1, 2, 333333);
            else if (req == UVC_GET_LEN) {
                resp.data[0] = sizeof(struct uvc_streaming_control);
                resp.data[1] = 0;
                resp.length = 2;
                ioctl(uvc_fd_, UVCIOC_SEND_RESPONSE, &resp);
                return;
            } else if (req == UVC_GET_INFO) {
                resp.data[0] = 0x03; // GET + SET
                resp.length = 1;
                ioctl(uvc_fd_, UVCIOC_SEND_RESPONSE, &resp);
                return;
            }
            resp.length = std::min<int32_t>(len, sizeof(sc));
            memcpy(resp.data, &sc, resp.length);
            ioctl(uvc_fd_, UVCIOC_SEND_RESPONSE, &resp);
            return;
        }

        // VideoControl interface (Camera Terminal unit=1, Processing Unit unit=2)
        pending_intf_ = intf;
        pending_cs_ = cs;
        int32_t rlen = std::min<int32_t>(len, sizeof(resp.data));
        resp.length = rlen;
        if (req == UVC_SET_CUR) {
            ioctl(uvc_fd_, UVCIOC_SEND_RESPONSE, &resp);
            return;
        }
        if (req == UVC_GET_INFO) {
            resp.data[0] = 0x03;
        } else if (req == UVC_GET_RES) {
            resp.data[0] = 1;
        } else if (unit == 1) { // Camera Terminal (AE Mode: 0x02 = Auto)
            resp.data[0] = 0x02;
        } else if (unit == 2) { // Processing Unit (Brightness: 0..255, def=128)
            uint16_t val = (req == UVC_GET_MIN) ? 0 : (req == UVC_GET_MAX ? 255 : 128);
            if (rlen >= 2) { resp.data[0] = val & 0xff; resp.data[1] = val >> 8; }
            else if (rlen == 1) resp.data[0] = val & 0xff;
        }
        ioctl(uvc_fd_, UVCIOC_SEND_RESPONSE, &resp);
    }

    void handle_data(const struct uvc_request_data* data) {
        if (pending_intf_ == 1 &&
            (pending_cs_ == UVC_VS_PROBE_CONTROL || pending_cs_ == UVC_VS_COMMIT_CONTROL)) {
            struct uvc_streaming_control sc {};
            memcpy(&sc, data->data, std::min<size_t>(data->length, sizeof(sc)));
            int frm = sc.bFrameIndex;
            if (frm < 1 || frm > 5) frm = 2;
            uint32_t iv = sc.dwFrameInterval ? sc.dwFrameInterval : 333333;
            fill_streaming_control(pending_cs_ == UVC_VS_PROBE_CONTROL ? &probe_ : &commit_,
                                   1, frm, iv);
            if (pending_cs_ == UVC_VS_COMMIT_CONTROL) {
                frame_dims(frm, out_w_, out_h_);
                out_interval_ = commit_.dwFrameInterval;
                ALOGI("UVC COMMIT: YUYV %ux%u interval=%u payload=%u",
                      out_w_, out_h_, out_interval_, commit_.dwMaxPayloadTransferSize);
            }
        }
    }

    void start_streaming() {
        stop_streaming();
        struct v4l2_format fmt {};
        fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        fmt.fmt.pix.width = out_w_;
        fmt.fmt.pix.height = out_h_;
        fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
        fmt.fmt.pix.sizeimage = out_w_ * out_h_ * 2;
        if (ioctl(uvc_fd_, VIDIOC_S_FMT, &fmt) < 0) {
            ALOGE("UVC S_FMT(%ux%u) failed: %s", out_w_, out_h_, strerror(errno));
            return;
        }
        out_w_ = fmt.fmt.pix.width;
        out_h_ = fmt.fmt.pix.height;

        // Set frame interval so uvc_video_prep_requests computes optimal ISO packet size
        struct v4l2_streamparm sp {};
        sp.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        sp.parm.output.timeperframe.numerator = out_interval_;
        sp.parm.output.timeperframe.denominator = 10000000;
        if (ioctl(uvc_fd_, VIDIOC_S_PARM, &sp) < 0) {
            ALOGW("UVC S_PARM failed: %s", strerror(errno));
        }

        struct v4l2_requestbuffers req {};
        req.count = 4;
        req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        req.memory = V4L2_MEMORY_MMAP;
        if (ioctl(uvc_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
            ALOGE("UVC REQBUFS failed: %s", strerror(errno));
            return;
        }

        uvc_bufs_.resize(req.count);
        for (uint32_t i = 0; i < req.count; ++i) {
            struct v4l2_buffer b {};
            b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            if (ioctl(uvc_fd_, VIDIOC_QUERYBUF, &b) < 0) return;
            void* ptr = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, uvc_fd_, b.m.offset);
            if (ptr == MAP_FAILED) return;
            uvc_bufs_[i] = {ptr, b.length};
            // Pre-fill initial buffers dark neutral grey
            memset(ptr, 0x80, std::min<size_t>(b.length, out_w_ * out_h_ * 2));
        }

        // Start IPU6 real sensor capture (if unavailable, test pattern keeps UVC alive)
        bool ipu_ok = ipu6_.start();
        ALOGI("UVC start_streaming: %ux%u ipu6=%s", out_w_, out_h_, ipu_ok ? "LIVE" : "FALLBACK");

        // IMPORTANT: Call VIDIOC_STREAMON BEFORE VIDIOC_QBUF so uvcg_video_enable()
        // runs uvc_video_prep_requests() and sets video->reqs_per_frame & video->req_size
        // prior to uvc_buffer_prepare() computing buf->req_payload_size!
        int type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        if (ioctl(uvc_fd_, VIDIOC_STREAMON, &type) < 0) {
            ALOGE("UVC STREAMON failed: %s", strerror(errno));
            stop_streaming();
            return;
        }

        for (uint32_t i = 0; i < uvc_bufs_.size(); ++i) {
            struct v4l2_buffer b {};
            struct timespec ts {};
            clock_gettime(CLOCK_MONOTONIC, &ts);
            b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            b.bytesused = out_w_ * out_h_ * 2;
            b.timestamp.tv_sec = ts.tv_sec;
            b.timestamp.tv_usec = ts.tv_nsec / 1000;
            if (ioctl(uvc_fd_, VIDIOC_QBUF, &b) < 0) {
                ALOGW("Initial UVC QBUF[%u] failed: %s", i, strerror(errno));
            }
        }
        frame_cnt_ = 0;
        streaming_ = true;
    }

    void stop_streaming() {
        if (streaming_) {
            int type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
            ioctl(uvc_fd_, VIDIOC_STREAMOFF, &type);
            streaming_ = false;
        }
        for (auto& b : uvc_bufs_) {
            if (b.ptr && b.ptr != MAP_FAILED) munmap(b.ptr, b.len);
        }
        uvc_bufs_.clear();
        struct v4l2_requestbuffers req {};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        req.memory = V4L2_MEMORY_MMAP;
        ioctl(uvc_fd_, VIDIOC_REQBUFS, &req);
        ipu6_.stop();
    }

    void push_ipu6_frame() {
        struct v4l2_buffer b {};
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        b.memory = V4L2_MEMORY_MMAP;
        if (ioctl(uvc_fd_, VIDIOC_DQBUF, &b) < 0) {
            // No UVC buffer ready yet: drop IPU6 frame cleanly so ISYS queue never backs up
            ipu6_.grab_and_process(isp_, nullptr, 0, 0);
            return;
        }
        if (b.index < uvc_bufs_.size()) {
            auto* dst = static_cast<uint8_t*>(uvc_bufs_[b.index].ptr);
            ipu6_.grab_and_process(isp_, dst, out_w_, out_h_);
            frame_cnt_++;
            if (frame_cnt_ == 1 || (frame_cnt_ % 150) == 0) {
                ALOGI("Streamed IPU6 frame #%u (%ux%u luma=%.1f gr=%.2f gb=%.2f exp=%d gain=%d)",
                      frame_cnt_, out_w_, out_h_, ipu6_.last_luma(),
                      isp_.gain_r(), isp_.gain_b(),
                      ipu6_.exp_cur(), ipu6_.gain_cur());
            }
            struct timespec ts {};
            clock_gettime(CLOCK_MONOTONIC, &ts);
            b.bytesused = out_w_ * out_h_ * 2;
            b.timestamp.tv_sec = ts.tv_sec;
            b.timestamp.tv_usec = ts.tv_nsec / 1000;
            ioctl(uvc_fd_, VIDIOC_QBUF, &b);
        }
    }

    void push_fallback_frame() {
        struct v4l2_buffer b {};
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        b.memory = V4L2_MEMORY_MMAP;
        if (ioctl(uvc_fd_, VIDIOC_DQBUF, &b) < 0) return;
        if (b.index < uvc_bufs_.size()) {
            auto* dst = static_cast<uint8_t*>(uvc_bufs_[b.index].ptr);
            SoftIsp::fill_test_pattern(dst, out_w_, out_h_, frame_cnt_);
            frame_cnt_++;
            if (frame_cnt_ == 1 || (frame_cnt_ % 150) == 0) {
                ALOGW("Streamed FALLBACK frame #%u (%ux%u)", frame_cnt_, out_w_, out_h_);
            }
            struct timespec ts {};
            clock_gettime(CLOCK_MONOTONIC, &ts);
            b.bytesused = out_w_ * out_h_ * 2;
            b.timestamp.tv_sec = ts.tv_sec;
            b.timestamp.tv_usec = ts.tv_nsec / 1000;
            ioctl(uvc_fd_, VIDIOC_QBUF, &b);
        }
    }

    int uvc_fd_ = -1;
    bool streaming_ = false;
    enum usb_device_speed usb_speed_ = USB_SPEED_SUPER;
    uint32_t out_w_ = 1280, out_h_ = 720, out_interval_ = 333333;
    uint32_t frame_cnt_ = 0;
    uint8_t pending_intf_ = 0;
    uint8_t pending_cs_ = 0;
    struct uvc_streaming_control probe_ {};
    struct uvc_streaming_control commit_ {};
    std::vector<MmapBuf> uvc_bufs_;
    Ipu6Capture ipu6_;
    SoftIsp isp_;
};

int main() {
    ALOGI("Starting redrix_ipu6_camd (IPU6+hi556 SoftISP -> UVC Gadget bridge)");
    UvcGadgetBridge bridge;
    while (!bridge.open_gadget()) {
        usleep(500000);
    }
    bridge.run_loop();
    return 0;
}


