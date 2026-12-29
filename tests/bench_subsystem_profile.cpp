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
#include "hl5_perf_diagnostics.h"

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
    std::cout << "=== HEROES LORE 5: SUBSYSTEM PROFILING BREAKDOWN ===" << std::endl;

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
    if (!loader.load_so("android/app/src/main/assets/libHeroesLore5.so", engine, 0x40000000)) {
        std::cerr << "Failed to load SO" << std::endl;
        return 1;
    }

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

    hl5::PerfDiagnostics diag;
    diag.set_enabled(true);

    const int NUM_FRAMES = 100;
    uint64_t total_emu_us = 0;
    uint64_t total_bridge_us = 0;
    uint64_t total_driver_us = 0;

    for (int i = 0; i < NUM_FRAMES; ++i) {
        diag.record_frame_start();

        uint64_t t0 = hl5::PerfDiagnostics::get_now_us();
        engine.call_function(update_sym, {km_instance});
        uint64_t t1 = hl5::PerfDiagnostics::get_now_us();

        uint64_t frame_emu_us = t1 - t0;
        total_emu_us += frame_emu_us;
        diag.record_emu_start(frame_emu_us);
        diag.record_guest_loop(frame_emu_us);
    }

    hl5::PerfSnapshot snap = diag.get_snapshot(60);
    std::cout << diag.format_report(60) << std::endl;

    std::cout << "\nSubsystem Time Percentage Breakdown:" << std::endl;
    double total_frame_ms = snap.avg_frame_time_ms;
    std::cout << "  Guest Emu Execution: " << (snap.emu_start_ms / total_frame_ms * 100.0) << " %" << std::endl;
    std::cout << "  GLES Bridge Calls:   " << (snap.gles_bridge_ops_ms / total_frame_ms * 100.0) << " %" << std::endl;
    std::cout << "  GLES Driver Calls:   " << (snap.gles_driver_calls_ms / total_frame_ms * 100.0) << " %" << std::endl;
    std::cout << "  Lock Wait:           " << (snap.lock_wait_ms / total_frame_ms * 100.0) << " %" << std::endl;

    return 0;
}
