#include <iostream>
#include <vector>
#include <chrono>
#include <algorithm>
#include <numeric>
#include <cassert>
#include <iomanip>
#include "arm32_native_engine.h"
#include "arm32_elf_loader.h"
#include "gles_bridge.h"
#include "vfs_adapter.h"
#include "jni_bridge_core.h"

#if !defined(__ANDROID__)
#include <errno.h>
#include <setjmp.h>
extern "C" {
int* __errno(void) { static int e; return &e; }
int sigsetjmp_compat(sigjmp_buf env, int savesigs) { return __sigsetjmp(env, savesigs); }
__asm__(".global sigsetjmp\n.type sigsetjmp, %function\nsigsetjmp:\nb __sigsetjmp\n");
}
#endif

int main() {
    std::cout << "=== HEROES LORE 5: BASELINE PERFORMANCE BENCHMARK ===" << std::endl;

    hl5::Arm32NativeEngine engine;
    if (!engine.initialize()) {
        std::cerr << "Failed to init engine" << std::endl;
        return 1;
    }

    hl5::GlesBridge gles;
    gles.initialize();
    gles.register_with_engine(engine);

    hl5::VfsAdapter vfs;
    vfs.register_with_engine(engine);

    hl5::Arm32ElfLoader loader;
    auto t_load_start = std::chrono::high_resolution_clock::now();
    if (!loader.load_so("android/app/src/main/assets/libHeroesLore5.so", engine, 0x40000000)) {
        std::cerr << "Failed to load SO" << std::endl;
        return 1;
    }
    auto t_load_end = std::chrono::high_resolution_clock::now();
    double elf_load_ms = std::chrono::duration<double, std::milli>(t_load_end - t_load_start).count();
    uint32_t make_inst_sym = loader.find_symbol("_ZN18MIDASKernelManager12makeInstanceEv");
    assert(make_inst_sym != 0);
    uint32_t km_instance = engine.call_function(make_inst_sym, {});
    assert(km_instance != 0);

    uint32_t init2d_sym = loader.find_symbol("_ZN18MIDASKernelManager12init2DScreenEv");
    assert(init2d_sym != 0);
    engine.call_function(init2d_sym, {km_instance});
    uint32_t create_tex_sym = loader.find_symbol("_ZN18MIDASKernelManager14createTexturesEv");
    assert(create_tex_sym != 0);
    engine.call_function(create_tex_sym, {km_instance});

    uint32_t update_sym = loader.find_symbol("_ZN18MIDASKernelManager12updateScreenEv");
    assert(update_sym != 0);

    // Warm-up 5 frames
    for (int i = 0; i < 5; ++i) {
        engine.call_function(update_sym, {km_instance});
    }

    // Benchmark 100 frames
    const int NUM_FRAMES = 100;
    std::vector<double> frame_times_ms(NUM_FRAMES);

    gles.reset_diagnostics();
    auto t_bench_start = std::chrono::high_resolution_clock::now();

    for (int i = 0; i < NUM_FRAMES; ++i) {
        auto t0 = std::chrono::high_resolution_clock::now();
        engine.call_function(update_sym, {km_instance});
        auto t1 = std::chrono::high_resolution_clock::now();
        frame_times_ms[i] = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }

    auto t_bench_end = std::chrono::high_resolution_clock::now();
    double total_bench_ms = std::chrono::duration<double, std::milli>(t_bench_end - t_bench_start).count();

    // Sort to calculate percentiles
    std::vector<double> sorted = frame_times_ms;
    std::sort(sorted.begin(), sorted.end());

    double p50 = sorted[sorted.size() * 50 / 100];
    double p95 = sorted[sorted.size() * 95 / 100];
    double p99 = sorted[sorted.size() * 99 / 100];
    double min_ft = sorted.front();
    double max_ft = sorted.back();
    double sum = std::accumulate(sorted.begin(), sorted.end(), 0.0);
    double avg = sum / sorted.size();
    double fps = (NUM_FRAMES * 1000.0) / total_bench_ms;

    // Count stutter frames (> 16.6ms or > 2x average)
    int stutter_count = 0;
    for (double ft : frame_times_ms) {
        if (ft > 16.67) stutter_count++;
    }

    const auto& diag = gles.diagnostics();

    std::cout << "\n--- WORKLOAD BENCHMARK RESULTS (" << NUM_FRAMES << " frames) ---" << std::endl;
    std::cout << "Total Elapsed Time:   " << total_bench_ms << " ms" << std::endl;
    std::cout << "Effective FPS:        " << fps << " FPS" << std::endl;
    std::cout << "Average Frame Time:   " << avg << " ms" << std::endl;
    std::cout << "Min Frame Time:       " << min_ft << " ms" << std::endl;
    std::cout << "Max Frame Time:       " << max_ft << " ms" << std::endl;
    std::cout << "P50 Frame Time:       " << p50 << " ms" << std::endl;
    std::cout << "P95 Frame Time:       " << p95 << " ms" << std::endl;
    std::cout << "P99 Frame Time:       " << p99 << " ms" << std::endl;
    std::cout << "Frames > 16.67ms:     " << stutter_count << " / " << NUM_FRAMES << " (" << (stutter_count * 100.0 / NUM_FRAMES) << "%)" << std::endl;
    std::cout << "GLES Total Calls:     " << diag.total_calls << " (" << (diag.total_calls / (double)NUM_FRAMES) << " calls/frame)" << std::endl;
    std::cout << "glDrawArrays Calls:   " << diag.draw_arrays_calls << " (" << (diag.draw_arrays_calls / (double)NUM_FRAMES) << " draws/frame)" << std::endl;
    std::cout << "glBindTexture Calls:  " << diag.bind_texture_calls << std::endl;

    return 0;
}
