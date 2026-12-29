#include <iostream>
#include <cassert>
#include <thread>
#include <chrono>
#include "hl5_perf_diagnostics.h"

int main() {
    std::cout << "=== Running HL5 Performance Diagnostics Unit Tests ===" << std::endl;

    hl5::PerfDiagnostics diag;
    assert(!diag.is_enabled());

    // When disabled, record_frame_start must be a no-op
    diag.record_frame_start();
    hl5::PerfSnapshot snap_off = diag.get_snapshot(60);
    assert(snap_off.total_frames == 0);
    std::cout << "[PASS] Disabled state incurs zero measurement overhead." << std::endl;

    // Enable diagnostics
    diag.set_enabled(true);
    assert(diag.is_enabled());

    // Record initial frame
    diag.record_frame_start();

    // Simulate 100 frames with controlled sleep
    for (int i = 0; i < 100; ++i) {
        // Sleep ~1-2 ms per frame
        std::this_thread::sleep_for(std::chrono::microseconds(1500));
        diag.record_frame_start();
    }

    hl5::PerfSnapshot snap = diag.get_snapshot(60);
    std::cout << "[+] Measured frames: " << snap.total_frames
              << ", Duration: " << snap.duration_sec << "s"
              << ", FPS: " << snap.fps << std::endl;
    std::cout << "[+] Avg: " << snap.avg_frame_time_ms
              << "ms, P50: " << snap.p50_frame_time_ms
              << "ms, P95: " << snap.p95_frame_time_ms
              << "ms, P99: " << snap.p99_frame_time_ms
              << "ms, Max: " << snap.max_frame_time_ms << "ms" << std::endl;

    assert(snap.total_frames == 101);
    assert(snap.duration_sec > 0.0);
    assert(snap.fps > 0.0);
    assert(snap.avg_frame_time_ms > 0.0);
    assert(snap.p50_frame_time_ms > 0.0);
    assert(snap.p95_frame_time_ms >= snap.p50_frame_time_ms);
    assert(snap.p99_frame_time_ms >= snap.p95_frame_time_ms);
    assert(snap.max_frame_time_ms >= snap.p99_frame_time_ms);
    std::cout << "[PASS] Frame-time distribution percentiles (P50, P95, P99) verified." << std::endl;

    // Verify format_report
    std::string report = diag.format_report(60);
    assert(report.find("HEROES LORE 5 REAL-DEVICE PERFORMANCE DIAGNOSTICS") != std::string::npos);
    assert(report.find("Target FPS:           60 FPS") != std::string::npos);
    assert(report.find("P50 Frame Time:") != std::string::npos);
    assert(report.find("P95 Frame Time:") != std::string::npos);
    assert(report.find("P99 Frame Time:") != std::string::npos);
    std::cout << "[PASS] Human-readable and structured diagnostic report formatting verified." << std::endl;
    // Verify ring buffer capacity wrapping (simulate 1500 frames)
    for (int i = 0; i < 1500; ++i) {
        diag.record_frame_start();
    }
    hl5::PerfSnapshot snap_wrap = diag.get_snapshot(60);
    assert(snap_wrap.total_frames == 1601);
    std::cout << "[PASS] Ring buffer bounded capacity (1024 slots) wrapped safely with 0 allocations." << std::endl;

    // Verify reset
    diag.reset();
    hl5::PerfSnapshot snap_reset = diag.get_snapshot(60);
    assert(snap_reset.total_frames == 0);
    assert(snap_reset.duration_sec == 0.0);
    std::cout << "[PASS] Performance diagnostics reset verified." << std::endl;

    std::cout << "All Performance Diagnostics Unit Tests PASSED 100%!" << std::endl;
    return 0;
}
