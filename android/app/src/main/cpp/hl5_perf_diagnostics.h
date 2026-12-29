#ifndef HL5_PERF_DIAGNOSTICS_H
#define HL5_PERF_DIAGNOSTICS_H

#include <stdint.h>
#include <stddef.h>
#include <chrono>
#include <vector>
#include <algorithm>
#include <string>
#include <sstream>
#include <iomanip>
#include <sys/resource.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstdio>
#ifdef __ANDROID__
#include <android/log.h>
#define PERF_LOG_TAG "HL5_PerfDiag"
#define PERF_LOGI(...) __android_log_print(ANDROID_LOG_INFO, PERF_LOG_TAG, __VA_ARGS__)
#else
#define PERF_LOGI(...) do {} while(0)
#endif

namespace hl5 {

struct PerfSnapshot {
    uint64_t total_frames = 0;
    double duration_sec = 0.0;
    double fps = 0.0;
    double avg_frame_time_ms = 0.0;
    double min_frame_time_ms = 0.0;
    double max_frame_time_ms = 0.0;
    double p50_frame_time_ms = 0.0;
    double p95_frame_time_ms = 0.0;
    double p99_frame_time_ms = 0.0;
    uint32_t frames_over_16ms = 0;
    uint32_t frames_over_33ms = 0;
    int32_t target_fps = 0;
    long peak_rss_kb = 0;
    long current_rss_kb = 0;
    double user_cpu_sec = 0.0;
    double sys_cpu_sec = 0.0;

    // Subsystem timing breakdown (average ms per frame)
    double emu_start_ms = 0.0;
    double guest_game_loop_ms = 0.0;
    double gles_bridge_ops_ms = 0.0;
    double gles_driver_calls_ms = 0.0;
    double texture_upload_ms = 0.0;
    double lock_wait_ms = 0.0;
};

class PerfDiagnostics {
public:
    static constexpr size_t RING_CAPACITY = 1024;

    PerfDiagnostics()
        : enabled_(false),
          ring_head_(0),
          ring_count_(0),
          window_frames_(0),
          window_duration_us_(0),
          window_frames_over_16ms_(0),
          window_frames_over_33ms_(0),
          window_max_us_(0),
          window_min_us_(UINT32_MAX),
          window_emu_start_us_(0),
          window_guest_loop_us_(0),
          window_gles_bridge_us_(0),
          window_gles_driver_us_(0),
          window_texture_upload_us_(0),
          window_lock_wait_us_(0),
          total_frames_(0),
          total_duration_us_(0),
          total_over_16ms_(0),
          total_over_33ms_(0),
          lifetime_max_us_(0),
          total_emu_start_us_(0),
          total_guest_loop_us_(0),
          total_gles_bridge_us_(0),
          total_gles_driver_us_(0),
          total_texture_upload_us_(0),
          total_lock_wait_us_(0) {
        ring_buffer_.resize(RING_CAPACITY, 0);
    }

    void set_enabled(bool enabled) {
        enabled_ = enabled;
        if (enabled) {
            reset();
        }
    }

    bool is_enabled() const { return enabled_; }

    void reset() {
        ring_head_ = 0;
        ring_count_ = 0;
        window_frames_ = 0;
        window_duration_us_ = 0;
        window_frames_over_16ms_ = 0;
        window_frames_over_33ms_ = 0;
        window_max_us_ = 0;
        window_min_us_ = UINT32_MAX;
        window_emu_start_us_ = 0;
        window_guest_loop_us_ = 0;
        window_gles_bridge_us_ = 0;
        window_gles_driver_us_ = 0;
        window_texture_upload_us_ = 0;
        window_lock_wait_us_ = 0;

        total_frames_ = 0;
        total_duration_us_ = 0;
        total_over_16ms_ = 0;
        total_over_33ms_ = 0;
        lifetime_max_us_ = 0;
        total_emu_start_us_ = 0;
        total_guest_loop_us_ = 0;
        total_gles_bridge_us_ = 0;
        total_gles_driver_us_ = 0;
        total_texture_upload_us_ = 0;
        total_lock_wait_us_ = 0;

        start_time_ = std::chrono::steady_clock::now();
        last_frame_time_ = start_time_;
    }

    static inline uint64_t get_now_us() {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    inline void record_emu_start(uint64_t us) {
        if (!enabled_) return;
        window_emu_start_us_ += us;
        total_emu_start_us_ += us;
    }
    inline void record_guest_loop(uint64_t us) {
        if (!enabled_) return;
        window_guest_loop_us_ += us;
        total_guest_loop_us_ += us;
    }
    inline void record_gles_bridge(uint64_t us) {
        if (!enabled_) return;
        window_gles_bridge_us_ += us;
        total_gles_bridge_us_ += us;
    }
    inline void record_gles_driver(uint64_t us) {
        if (!enabled_) return;
        window_gles_driver_us_ += us;
        total_gles_driver_us_ += us;
    }
    inline void record_texture_upload(uint64_t us) {
        if (!enabled_) return;
        window_texture_upload_us_ += us;
        total_texture_upload_us_ += us;
    }
    inline void record_lock_wait(uint64_t us) {
        if (!enabled_) return;
        window_lock_wait_us_ += us;
        total_lock_wait_us_ += us;
    }

    // Hot path: call on every frame on GLThread. Zero heap allocation, minimal CPU overhead.
    inline void record_frame_start() {
        if (!enabled_) return;
        auto now = std::chrono::steady_clock::now();
        uint64_t delta_us = std::chrono::duration_cast<std::chrono::microseconds>(now - last_frame_time_).count();
        last_frame_time_ = now;

        if (total_frames_ == 0) {
            total_frames_ = 1;
            return;
        }

        uint32_t dur_us = static_cast<uint32_t>((delta_us > 10000000ULL) ? 10000000ULL : delta_us);

        ring_buffer_[ring_head_] = dur_us;
        ring_head_ = (ring_head_ + 1) % RING_CAPACITY;
        if (ring_count_ < RING_CAPACITY) ring_count_++;

        total_frames_++;
        total_duration_us_ += dur_us;
        if (dur_us > lifetime_max_us_) lifetime_max_us_ = dur_us;
        if (dur_us > 16667) total_over_16ms_++;
        if (dur_us > 33333) total_over_33ms_++;

        window_frames_++;
        window_duration_us_ += dur_us;
        if (dur_us > window_max_us_) window_max_us_ = dur_us;
        if (dur_us < window_min_us_) window_min_us_ = dur_us;
        if (dur_us > 16667) window_frames_over_16ms_++;
        if (dur_us > 33333) window_frames_over_33ms_++;

        if (window_frames_ >= 300) {
            emit_periodic_log();
        }
    }

    PerfSnapshot get_snapshot(int32_t target_fps = 60) const {
        PerfSnapshot s;
        s.total_frames = total_frames_;
        s.target_fps = target_fps;
        s.duration_sec = total_duration_us_ / 1000000.0;
        s.fps = (s.duration_sec > 0.0) ? (total_frames_ / s.duration_sec) : 0.0;
        s.avg_frame_time_ms = (total_frames_ > 0) ? ((total_duration_us_ / 1000.0) / total_frames_) : 0.0;
        s.max_frame_time_ms = lifetime_max_us_ / 1000.0;
        s.frames_over_16ms = total_over_16ms_;
        s.frames_over_33ms = total_over_33ms_;

        if (total_frames_ > 0) {
            s.emu_start_ms = (total_emu_start_us_ / 1000.0) / total_frames_;
            s.guest_game_loop_ms = (total_guest_loop_us_ / 1000.0) / total_frames_;
            s.gles_bridge_ops_ms = (total_gles_bridge_us_ / 1000.0) / total_frames_;
            s.gles_driver_calls_ms = (total_gles_driver_us_ / 1000.0) / total_frames_;
            s.texture_upload_ms = (total_texture_upload_us_ / 1000.0) / total_frames_;
            s.lock_wait_ms = (total_lock_wait_us_ / 1000.0) / total_frames_;
        }

        // Calculate percentiles from the ring buffer
        if (ring_count_ > 0) {
            std::vector<uint32_t> sorted(ring_count_);
            for (size_t i = 0; i < ring_count_; ++i) {
                sorted[i] = ring_buffer_[i];
            }
            std::sort(sorted.begin(), sorted.end());
            s.min_frame_time_ms = sorted.front() / 1000.0;
            s.p50_frame_time_ms = sorted[sorted.size() * 50 / 100] / 1000.0;
            s.p95_frame_time_ms = sorted[sorted.size() * 95 / 100] / 1000.0;
            s.p99_frame_time_ms = sorted[sorted.size() * 99 / 100] / 1000.0;
        }

        struct rusage usage;
        if (getrusage(RUSAGE_SELF, &usage) == 0) {
            s.peak_rss_kb = usage.ru_maxrss;
            s.user_cpu_sec = usage.ru_utime.tv_sec + (usage.ru_utime.tv_usec / 1000000.0);
            s.sys_cpu_sec = usage.ru_stime.tv_sec + (usage.ru_stime.tv_usec / 1000000.0);
        }

        s.current_rss_kb = read_current_rss_kb();
        return s;
    }

    std::string format_report(int32_t target_fps = 60) const {
        PerfSnapshot s = get_snapshot(target_fps);
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2);
        oss << "=== HEROES LORE 5 REAL-DEVICE PERFORMANCE DIAGNOSTICS ===\n"
            << "Status:               " << (enabled_ ? "ACTIVE" : "DISABLED") << "\n"
            << "Measurement Duration: " << s.duration_sec << " s (" << s.total_frames << " frames)\n"
            << "Target FPS:           " << s.target_fps << " FPS\n"
            << "Effective FPS:        " << s.fps << " FPS\n"
            << "Average Frame Time:   " << s.avg_frame_time_ms << " ms\n"
            << "Min Frame Time:       " << s.min_frame_time_ms << " ms\n"
            << "P50 Frame Time:       " << s.p50_frame_time_ms << " ms\n"
            << "P95 Frame Time:       " << s.p95_frame_time_ms << " ms\n"
            << "P99 Frame Time:       " << s.p99_frame_time_ms << " ms\n"
            << "Longest (Max) Frame:  " << s.max_frame_time_ms << " ms\n"
            << "Frames > 16.67ms:     " << s.frames_over_16ms
            << " (" << (s.total_frames > 0 ? (s.frames_over_16ms * 100.0 / s.total_frames) : 0.0) << "%)\n"
            << "Frames > 33.33ms:     " << s.frames_over_33ms
            << " (" << (s.total_frames > 0 ? (s.frames_over_33ms * 100.0 / s.total_frames) : 0.0) << "%)\n"
            << "--- Subsystem Breakdown (Avg per frame) ---\n"
            << "Unicorn Emu Start:    " << s.emu_start_ms << " ms\n"
            << "Guest Game Loop:      " << s.guest_game_loop_ms << " ms\n"
            << "GLES Bridge Ops:      " << s.gles_bridge_ops_ms << " ms\n"
            << "GLES Driver Calls:    " << s.gles_driver_calls_ms << " ms\n"
            << "Texture Uploads:      " << s.texture_upload_ms << " ms\n"
            << "Lock Wait Time:       " << s.lock_wait_ms << " ms\n"
            << "--- Host Resource Utilization ---\n"
            << "Peak RSS (getrusage): " << (s.peak_rss_kb / 1024.0) << " MB (" << s.peak_rss_kb << " KB)\n"
            << "Current RSS (/proc):  " << (s.current_rss_kb / 1024.0) << " MB (" << s.current_rss_kb << " KB)\n"
            << "Process CPU (User):   " << s.user_cpu_sec << " s\n"
            << "Process CPU (System): " << s.sys_cpu_sec << " s\n"
            << "=========================================================";
        return oss.str();
    }

private:
    void emit_periodic_log() {
        if (window_frames_ == 0) return;
        double win_sec = window_duration_us_ / 1000000.0;
        double win_fps = (win_sec > 0.0) ? (window_frames_ / win_sec) : 0.0;
        double win_avg_ms = (window_duration_us_ / 1000.0) / window_frames_;
        double win_min_ms = (window_min_us_ == UINT32_MAX) ? 0.0 : (window_min_us_ / 1000.0);
        double win_max_ms = window_max_us_ / 1000.0;
        double pct_16ms = (window_frames_over_16ms_ * 100.0) / window_frames_;
        double pct_33ms = (window_frames_over_33ms_ * 100.0) / window_frames_;
        long cur_rss = read_current_rss_kb();

        double avg_emu_ms = (window_emu_start_us_ / 1000.0) / window_frames_;
        double avg_loop_ms = (window_guest_loop_us_ / 1000.0) / window_frames_;
        double avg_bridge_ms = (window_gles_bridge_us_ / 1000.0) / window_frames_;
        double avg_driver_ms = (window_gles_driver_us_ / 1000.0) / window_frames_;
        double avg_upload_ms = (window_texture_upload_us_ / 1000.0) / window_frames_;
        double avg_lock_ms = (window_lock_wait_us_ / 1000.0) / window_frames_;

        PERF_LOGI("HL5_PERF: %u frames in %.2fs (%.1f FPS) | Avg: %.2fms [Emu: %.2fms | Loop: %.2fms | GLES-Bridge: %.2fms | Driver: %.2fms | Upload: %.2fms | Lock: %.2fms] | Min/Max: %.2f/%.2fms | >16.6ms: %u (%.1f%%) | >33.3ms: %u (%.1f%%) | RSS: %ldKB",
                  static_cast<unsigned>(window_frames_), win_sec, win_fps,
                  win_avg_ms, avg_emu_ms, avg_loop_ms, avg_bridge_ms, avg_driver_ms, avg_upload_ms, avg_lock_ms,
                  win_min_ms, win_max_ms,
                  window_frames_over_16ms_, pct_16ms,
                  window_frames_over_33ms_, pct_33ms,
                  cur_rss);

        window_frames_ = 0;
        window_duration_us_ = 0;
        window_frames_over_16ms_ = 0;
        window_frames_over_33ms_ = 0;
        window_max_us_ = 0;
        window_min_us_ = UINT32_MAX;
        window_emu_start_us_ = 0;
        window_guest_loop_us_ = 0;
        window_gles_bridge_us_ = 0;
        window_gles_driver_us_ = 0;
        window_texture_upload_us_ = 0;
        window_lock_wait_us_ = 0;
    }

    static long read_current_rss_kb() {
        int fd = open("/proc/self/statm", O_RDONLY);
        if (fd < 0) return 0;
        char buf[64];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) return 0;
        buf[n] = '\0';
        long size = 0, resident = 0;
        if (sscanf(buf, "%ld %ld", &size, &resident) == 2) {
            long page_size_kb = sysconf(_SC_PAGESIZE) / 1024;
            return resident * page_size_kb;
        }
        return 0;
    }

    bool enabled_;
    std::vector<uint32_t> ring_buffer_;
    size_t ring_head_;
    size_t ring_count_;

    uint32_t window_frames_;
    uint64_t window_duration_us_;
    uint32_t window_frames_over_16ms_;
    uint32_t window_frames_over_33ms_;
    uint32_t window_max_us_;
    uint32_t window_min_us_;
    uint64_t window_emu_start_us_;
    uint64_t window_guest_loop_us_;
    uint64_t window_gles_bridge_us_;
    uint64_t window_gles_driver_us_;
    uint64_t window_texture_upload_us_;
    uint64_t window_lock_wait_us_;

    uint64_t total_frames_;
    uint64_t total_duration_us_;
    uint32_t total_over_16ms_;
    uint32_t total_over_33ms_;
    uint32_t lifetime_max_us_;
    uint64_t total_emu_start_us_;
    uint64_t total_guest_loop_us_;
    uint64_t total_gles_bridge_us_;
    uint64_t total_gles_driver_us_;
    uint64_t total_texture_upload_us_;
    uint64_t total_lock_wait_us_;

    std::chrono::steady_clock::time_point start_time_;
    std::chrono::steady_clock::time_point last_frame_time_;
};

} // namespace hl5

#endif // HL5_PERF_DIAGNOSTICS_H
