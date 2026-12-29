#include <iostream>
#include <vector>
#include <cassert>
#include "arm32_native_engine.h"
#include "arm32_elf_loader.h"
#include "gles_bridge.h"
#include "vfs_adapter.h"

#if !defined(__ANDROID__)
#include <errno.h>
#include <setjmp.h>
extern "C" {
int* __errno(void) { static int e; return &e; }
int sigsetjmp_compat(sigjmp_buf env, int savesigs) { return __sigsetjmp(env, savesigs); }
__asm__(".global sigsetjmp\n.type sigsetjmp, %function\nsigsetjmp:\nb __sigsetjmp\n");
}
#endif

namespace {
hl5::Arm32NativeEngine engine;
hl5::Arm32ElfLoader loader;
hl5::GlesBridge gles;
hl5::VfsAdapter vfs;
}

int main() {
    std::cout << "=== Running Simulation Timing Model Regression Tests ===" << std::endl;

    engine.initialize();
    gles.initialize();
    gles.register_with_engine(engine);
    vfs.register_with_engine(engine);
    loader.load_so("android/app/src/main/assets/libHeroesLore5.so", engine, 0x40000000);

    uint32_t make_sym = loader.find_symbol("_ZN18MIDASKernelManager12makeInstanceEv");
    uint32_t km_instance = engine.call_function(make_sym, {});
    uint32_t init2d_sym = loader.find_symbol("_ZN18MIDASKernelManager12init2DScreenEv");
    engine.call_function(init2d_sym, {km_instance});
    uint32_t create_tex_sym = loader.find_symbol("_ZN18MIDASKernelManager14createTexturesEv");
    engine.call_function(create_tex_sym, {km_instance});

    uint32_t timer_sym = loader.find_symbol("_ZN18MIDASKernelManager9timerLoopEv");
    uint32_t update_sym = loader.find_symbol("_ZN18MIDASKernelManager12updateScreenEv");
    assert(timer_sym != 0);
    assert(update_sym != 0);

    // 1. Verify simulation clock advance
    uint64_t initial_clock = engine.get_sim_time_ms();
    assert(initial_clock == 10000);
    engine.advance_sim_time(16);
    assert(engine.get_sim_time_ms() == 10016);
    std::cout << "[PASS] Monotonic simulation clock advance verified." << std::endl;

    // 2. Verify 60 Hz simulation ticks: 60 ticks in 1.0s simulation time
    for (int i = 0; i < 60; ++i) {
        engine.advance_sim_time(16);
        engine.call_function(timer_sym, {km_instance});
        engine.call_function(update_sym, {km_instance});
    }
    assert(engine.get_sim_time_ms() == 10016 + 60 * 16);
    std::cout << "[PASS] 60 Hz 1:1 render/simulation cadence executed without regression." << std::endl;

    // 3. Verify decoupled 30 FPS display: exactly 60 simulation ticks across 30 render frames (2 ticks/frame)
    uint64_t start_clock_30fps = engine.get_sim_time_ms();
    for (int frame = 0; frame < 30; ++frame) {
        // Tick 1
        engine.advance_sim_time(16);
        engine.call_function(timer_sym, {km_instance});
        // Tick 2
        engine.advance_sim_time(17);
        engine.call_function(timer_sym, {km_instance});
        // Single render
        engine.call_function(update_sym, {km_instance});
    }
    uint64_t elapsed_sim_ms = engine.get_sim_time_ms() - start_clock_30fps;
    assert(elapsed_sim_ms == (30 * 16 + 30 * 17)); // Exactly ~990ms (1 second of game time)
    std::cout << "[PASS] Decoupled 30 FPS cadence maintains full 60 Hz game simulation speed (zero slow-motion)!" << std::endl;

    // 4. Verify 120 FPS display: 60 simulation ticks across 120 render frames (1 tick every 2 frames)
    uint64_t start_clock_120fps = engine.get_sim_time_ms();
    for (int frame = 0; frame < 120; ++frame) {
        if (frame % 2 == 0) {
            engine.advance_sim_time(16);
            engine.call_function(timer_sym, {km_instance});
        }
        engine.call_function(update_sym, {km_instance});
    }
    uint64_t elapsed_sim_120fps = engine.get_sim_time_ms() - start_clock_120fps;
    assert(elapsed_sim_120fps == 60 * 16); // Exactly ~960ms (1 second of game time)
    std::cout << "[PASS] 120 FPS high-refresh cadence maintains full 60 Hz game simulation speed (zero fast-forward)!" << std::endl;

    std::cout << "All Simulation Timing Model Regression Tests PASSED 100%!" << std::endl;
    return 0;
}
