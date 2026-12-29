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

namespace {
hl5::Arm32NativeEngine g_engine;
hl5::Arm32ElfLoader    g_loader;
hl5::GlesBridge        g_gles;
hl5::VfsAdapter        g_vfs;
hl5::TypedHandleTable  g_table;
hl5::PerfDiagnostics   g_diag;

uint32_t g_jnienv32_ptr = 0;
uint32_t g_javavm32_ptr = 0;
uint32_t g_thiz_handle = 0;
uint32_t g_km_instance = 0;
uint32_t g_game_instance = 0;

std::unordered_map<std::string, int> g_name_to_id;
std::unordered_map<int, std::string> g_id_to_name;

void setup_jni_bridge() {
    uint32_t table_vaddr = g_engine.allocate_heap(1024, 4096);
    g_jnienv32_ptr = g_engine.allocate_heap(4, 4);
    g_engine.write_memory(g_jnienv32_ptr, &table_vaddr, 4);

    uint32_t vm_table_vaddr = g_engine.allocate_heap(1024, 4096);
    g_javavm32_ptr = g_engine.allocate_heap(4, 4);
    g_engine.write_memory(g_javavm32_ptr, &vm_table_vaddr, 4);

    g_engine.register_host_hook("JavaVM::GetEnv", [](const std::vector<uint32_t>& args) -> uint32_t {
        if (args.size() > 1 && args[1] != 0) {
            g_engine.write_memory(args[1], &g_jnienv32_ptr, 4);
        }
        return 0;
    });
    uint32_t get_env_tramp = g_engine.get_or_create_hook("JavaVM::GetEnv");
    g_engine.write_memory(vm_table_vaddr + 0x18, &get_env_tramp, 4);

    g_engine.register_host_hook("JNIEnv::GetVersion", [](const std::vector<uint32_t>&) -> uint32_t {
        return 0x00010006;
    });
    uint32_t get_ver_tramp = g_engine.get_or_create_hook("JNIEnv::GetVersion");
    g_engine.write_memory(table_vaddr + 0x10, &get_ver_tramp, 4);

    g_engine.register_host_hook("JNIEnv::FindClass", [](const std::vector<uint32_t>& args) -> uint32_t {
        std::string name = g_engine.read_string(args[1]);
        return g_table.allocate(hl5::HandleType::LOCAL_REF, nullptr, name);
    });
    uint32_t find_cls_tramp = g_engine.get_or_create_hook("JNIEnv::FindClass");
    g_engine.write_memory(table_vaddr + 0x18, &find_cls_tramp, 4);

    g_engine.register_host_hook("JNIEnv::GetStaticMethodID", [](const std::vector<uint32_t>& args) -> uint32_t {
        const hl5::HostObjectDescriptor* cls_desc = g_table.find_descriptor(args[1]);
        std::string cls_name = cls_desc ? cls_desc->class_name : "";
        std::string name = g_engine.read_string(args[2]);
        std::string sig  = g_engine.read_string(args[3]);
        return g_table.allocate(hl5::HandleType::METHOD_ID, nullptr, cls_name + "/" + name, sig);
    });
    uint32_t get_smid_tramp = g_engine.get_or_create_hook("JNIEnv::GetStaticMethodID");
    g_engine.write_memory(table_vaddr + 0x1C4, &get_smid_tramp, 4);

    g_engine.register_host_hook("JNIEnv::CallStaticIntMethodV", [](const std::vector<uint32_t>& args) -> uint32_t {
        const hl5::HostObjectDescriptor* desc = g_table.find_descriptor(args[2]);
        std::string key = desc ? desc->class_name : "";
        if (key.find("getUniqueNumberFromStrings") != std::string::npos) {
            uint32_t str_handle = 0;
            g_engine.read_memory(args[3], &str_handle, 4);
            const hl5::HostObjectDescriptor* s_desc = g_table.find_descriptor(str_handle);
            std::string s = s_desc ? s_desc->class_name : "";
            if (g_name_to_id.find(s) == g_name_to_id.end()) {
                int id = g_name_to_id.size() + 1;
                g_name_to_id[s] = id;
                g_id_to_name[id] = s;
            }
            return g_name_to_id[s];
        }
        if (key.find("freeMemory") != std::string::npos) return 64 * 1024 * 1024;
        if (key.find("totalMemory") != std::string::npos) return 128 * 1024 * 1024;
        return 0;
    });
    uint32_t call_s_int_tramp = g_engine.get_or_create_hook("JNIEnv::CallStaticIntMethodV");
    g_engine.write_memory(table_vaddr + 0x208, &call_s_int_tramp, 4);

    g_engine.register_host_hook("JNIEnv::CallStaticObjectMethodV", [](const std::vector<uint32_t>& args) -> uint32_t {
        const hl5::HostObjectDescriptor* desc = g_table.find_descriptor(args[2]);
        std::string key = desc ? desc->class_name : "";
        if (key.find("getUniqueAssetNameFromID") != std::string::npos) {
            uint32_t id = 0;
            g_engine.read_memory(args[3], &id, 4);
            std::string name = g_id_to_name.count(id) ? g_id_to_name[id] : "";
            return g_table.allocate(hl5::HandleType::LOCAL_REF, nullptr, name, "java/lang/String");
        }
        if (key.find("getMin") != std::string::npos) {
            return g_table.allocate(hl5::HandleType::LOCAL_REF, nullptr, "01000000000", "java/lang/String");
        }
        return 0;
    });
    uint32_t call_s_obj_tramp = g_engine.get_or_create_hook("JNIEnv::CallStaticObjectMethodV");
    g_engine.write_memory(table_vaddr + 0x1CC, &call_s_obj_tramp, 4);

    g_engine.register_host_hook("JNIEnv::CallStaticVoidMethodV", [](const std::vector<uint32_t>&) -> uint32_t {
        return 0;
    });
    uint32_t call_s_void_tramp = g_engine.get_or_create_hook("JNIEnv::CallStaticVoidMethodV");
    g_engine.write_memory(table_vaddr + 0x238, &call_s_void_tramp, 4);

    g_engine.register_host_hook("JNIEnv::NewStringUTF", [](const std::vector<uint32_t>& args) -> uint32_t {
        std::string s = g_engine.read_string(args[1]);
        return g_table.allocate(hl5::HandleType::LOCAL_REF, nullptr, s, "java/lang/String");
    });
    uint32_t new_str_tramp = g_engine.get_or_create_hook("JNIEnv::NewStringUTF");
    g_engine.write_memory(table_vaddr + 0x294, &new_str_tramp, 4);
    g_engine.write_memory(table_vaddr + 0x29C, &new_str_tramp, 4);

    g_engine.register_host_hook("JNIEnv::GetStringUTFChars", [](const std::vector<uint32_t>& args) -> uint32_t {
        const hl5::HostObjectDescriptor* desc = g_table.find_descriptor(args[1]);
        std::string s = desc ? desc->class_name : "";
        return g_engine.write_string(s);
    });
    uint32_t get_str_tramp = g_engine.get_or_create_hook("JNIEnv::GetStringUTFChars");
    g_engine.write_memory(table_vaddr + 0x2A4, &get_str_tramp, 4);

    g_engine.register_host_hook("JNIEnv::ReleaseStringUTFChars", [](const std::vector<uint32_t>&) -> uint32_t {
        return 0;
    });
    uint32_t rel_str_tramp = g_engine.get_or_create_hook("JNIEnv::ReleaseStringUTFChars");
    g_engine.write_memory(table_vaddr + 0x2A8, &rel_str_tramp, 4);

    g_engine.register_host_hook("JNIEnv::GetJavaVM", [](const std::vector<uint32_t>& args) -> uint32_t {
        if (args.size() > 1 && args[1] != 0) {
            g_engine.write_memory(args[1], &g_javavm32_ptr, 4);
        }
        return 0;
    });
    uint32_t get_vm_tramp = g_engine.get_or_create_hook("JNIEnv::GetJavaVM");
    g_engine.write_memory(table_vaddr + 0x36C, &get_vm_tramp, 4);

    g_thiz_handle = g_table.allocate(hl5::HandleType::LOCAL_REF, nullptr, "co/kr/eamobile/CletEntry");
}
} // namespace

int main() {
    std::cout << "=== HEROES LORE 5: MAIN MENU VS IN-GAME GAMEPLAY PROFILE ===" << std::endl;

    g_engine.initialize();
    g_gles.initialize();
    g_gles.register_with_engine(g_engine);
    g_vfs.register_with_engine(g_engine);
    g_engine.set_perf_diagnostics(&g_diag);
    g_gles.set_perf_diagnostics(&g_diag);

    setup_jni_bridge();

    if (!g_loader.load_so("android/app/src/main/assets/libHeroesLore5.so", g_engine, 0x40000000)) {
        std::cerr << "Failed to load SO" << std::endl;
        return 1;
    }

    // 1. Stage 1: nativeInitKernel
    uint32_t init_k_sym = g_loader.find_symbol("Java_co_kr_eamobile_CletEntry_nativeInitKernel");
    g_engine.call_function(init_k_sym, {g_jnienv32_ptr, g_thiz_handle});

    uint32_t make_sym = g_loader.find_symbol("_ZN18MIDASKernelManager12makeInstanceEv");
    if (make_sym) g_km_instance = g_engine.call_function(make_sym, {});
    if (g_km_instance != 0) {
        uint32_t w = 400, h = 240;
        g_engine.write_memory(g_km_instance + 0x624, &w, 4);
        g_engine.write_memory(g_km_instance + 0x628, &h, 4);
        uint32_t init2d = g_loader.find_symbol("_ZN18MIDASKernelManager12init2DScreenEv");
        if (init2d) g_engine.call_function(init2d, {g_km_instance});
        uint32_t tex = g_loader.find_symbol("_ZN18MIDASKernelManager14createTexturesEv");
        if (tex) g_engine.call_function(tex, {g_km_instance});
    }

    // 2. Stage 2: nativeInitDisplay
    uint32_t init_d_sym = g_loader.find_symbol("Java_co_kr_eamobile_CletEntry_nativeInitDisplay");
    float mag = 2.0f;
    uint32_t mag_bits = 0;
    memcpy(&mag_bits, &mag, sizeof(float));
    g_engine.call_function(init_d_sym, {
        g_jnienv32_ptr, g_thiz_handle,
        800, 480,
        5, 6, 5, 0,
        400, 240, 0, 0,
        0, mag_bits, 0, 0,
        0, 0
    }, 10000000);
    // 3. Stage 3: nativeInitFileStorage
    uint32_t init_fs_sym = g_loader.find_symbol("Java_co_kr_eamobile_CletEntry_nativeInitFileStorage");
    uint32_t int_h = g_table.allocate(hl5::HandleType::LOCAL_REF, nullptr, "/tmp/hl5_int", "java/lang/String");
    uint32_t ext_h = g_table.allocate(hl5::HandleType::LOCAL_REF, nullptr, "/tmp/hl5_ext", "java/lang/String");
    g_engine.call_function(init_fs_sym, {g_jnienv32_ptr, g_thiz_handle, int_h, ext_h});

    // 4. Stage 4: nativeInitVFS
    int vfs_fd = open("android/app/src/main/assets/data.vfs.mp3", O_RDONLY);
    assert(vfs_fd >= 0);
    off_t vfs_len = lseek(vfs_fd, 0, SEEK_END);
    lseek(vfs_fd, 0, SEEK_SET);
    uint32_t fd_h = g_vfs.register_asset(vfs_fd, 0, vfs_len);
    uint32_t init_vfs_sym = g_loader.find_symbol("Java_co_kr_eamobile_CletEntry_nativeInitVFS");
    g_engine.call_function(init_vfs_sym, {g_jnienv32_ptr, g_thiz_handle, fd_h, 0, 0, 0, static_cast<uint32_t>(vfs_len), 0});

    // 5. Stage 5: nativeInitAudioConfiguration
    uint32_t init_aud_sym = g_loader.find_symbol("Java_co_kr_eamobile_CletEntry_nativeInitAudioConfiguration");
    g_engine.call_function(init_aud_sym, {g_jnienv32_ptr, g_thiz_handle, 202400});

    // 6. Stage 6: nativeStartApp
    uint32_t start_app_sym = g_loader.find_symbol("Java_co_kr_eamobile_CletEntry_nativeStartApp");
    g_engine.call_function(start_app_sym, {g_jnienv32_ptr, g_thiz_handle}, 0);

    g_engine.read_memory(0x40164368, &g_game_instance, 4);
    assert(g_game_instance >= 0x40000000);

    uint32_t loop_sym = g_loader.find_symbol("Java_co_kr_eamobile_CletEntry_nativeLoop");
    uint32_t touch_sym = g_loader.find_symbol("Java_co_kr_eamobile_CletEntry_nativeTouchHandleEvent");
    uint32_t load_logo_sym = g_loader.find_symbol("_ZN13StateMainMenu14LoadLogoSpriteEa");
    uint32_t set_state_sym = g_loader.find_symbol("_ZN13StateMainMenu8SetStateEa");
    uint32_t set_sub_sym = g_loader.find_symbol("_ZN13StateMainMenu11SetSubStateEa");

    // Advance to Main Menu (State 4)
    std::cout << "[+] Advancing frames to reach State 4 (Main Menu)..." << std::endl;
    int cur_s = -1, cur_ss = -1;
    for (int frame = 1; frame <= 180; ++frame) {
        uint32_t st_ptr = 0;
        g_engine.read_memory(g_game_instance + 0x27c, &st_ptr, 4);
        if (st_ptr >= 0x40000000) {
            uint32_t vt = 0;
            g_engine.read_memory(st_ptr, &vt, 4);
            int8_t s = -1, ss = -1;
            g_engine.read_memory(st_ptr + 0xc, &s, 1);
            g_engine.read_memory(st_ptr + 0xd, &ss, 1);
            cur_s = s;
            cur_ss = ss;

            uint8_t flag = 'N';
            g_engine.write_memory(g_game_instance + 42, &flag, 1);
            flag = 1;
            g_engine.write_memory(g_game_instance + 142, &flag, 1);

            if (vt == 0x40163ae0) {
                if (s == 0) {
                    g_engine.call_function(load_logo_sym, {st_ptr, 0});
                    g_engine.call_function(set_state_sym, {st_ptr, 2});
                } else if (s == 2 && ss == 1) {
                    g_engine.call_function(load_logo_sym, {st_ptr, 1});
                    g_engine.call_function(set_sub_sym, {st_ptr, 3});
                } else if (s == 3 && ss == 1) {
                    // Tap Title Screen -> advances to Main Menu (State 4)
                    g_engine.call_function(touch_sym, {g_jnienv32_ptr, g_thiz_handle, 0x13, 200, 120, 0});
                    g_engine.call_function(touch_sym, {g_jnienv32_ptr, g_thiz_handle, 0x14, 200, 120, 0});
                }
            }
        }
        g_engine.call_function(loop_sym, {g_jnienv32_ptr, g_thiz_handle}, 10000000);
        if (cur_s == 4) break;
    }

    std::cout << "[+] Current state: " << cur_s << "." << cur_ss << " (State 4 = Main Menu)" << std::endl;
    assert(cur_s == 4);

    // ==========================================
    // BENCHMARK 1: MAIN MENU (State 4)
    // ==========================================
    std::cout << "\n>>> Profiling 100 frames in MAIN MENU (State 4) <<<" << std::endl;
    g_diag.reset();
    g_diag.set_enabled(true);
    g_gles.reset_diagnostics();

    for (int i = 0; i < 100; ++i) {
        g_diag.record_frame_start();
        g_engine.call_function(loop_sym, {g_jnienv32_ptr, g_thiz_handle}, 10000000);
    }

    hl5::PerfSnapshot menu_snap = g_diag.get_snapshot(60);
    const auto& menu_gles = g_gles.diagnostics();

    std::cout << "--- MAIN MENU METRICS ---" << std::endl;
    std::cout << "Average Frame Time: " << menu_snap.avg_frame_time_ms << " ms" << std::endl;
    std::cout << "P50 Frame Time:     " << menu_snap.p50_frame_time_ms << " ms" << std::endl;
    std::cout << "P95 Frame Time:     " << menu_snap.p95_frame_time_ms << " ms" << std::endl;
    std::cout << "P99 Frame Time:     " << menu_snap.p99_frame_time_ms << " ms" << std::endl;
    std::cout << "Max Frame Time:     " << menu_snap.max_frame_time_ms << " ms" << std::endl;
    std::cout << "Effective FPS:      " << menu_snap.fps << " FPS" << std::endl;
    std::cout << "GLES Total Calls:   " << menu_gles.total_calls << " (" << (menu_gles.total_calls / 100.0) << " / frame)" << std::endl;
    std::cout << "glDrawArrays Calls: " << menu_gles.draw_arrays_calls << " (" << (menu_gles.draw_arrays_calls / 100.0) << " / frame)" << std::endl;
    std::cout << "glBindTexture Calls:" << menu_gles.bind_texture_calls << " (" << (menu_gles.bind_texture_calls / 100.0) << " / frame)" << std::endl;
    std::cout << "Emu Start Time:     " << menu_snap.emu_start_ms << " ms / frame" << std::endl;

    // ==========================================
    // TRANSITION TO STATEGAME (In-Game Gameplay)
    // ==========================================
    std::cout << "\n[+] Transitioning to StateGame (NewGame slot=0, class=0)..." << std::endl;
    uint32_t st_ptr = 0;
    g_engine.read_memory(g_game_instance + 0x27c, &st_ptr, 4);

    // Call StateMainMenu::NewGame(slot=0, class=0) at 0x4011b1bc
    g_engine.call_function(0x4011b1bc, {st_ptr, 0, 0});
    g_engine.call_function(loop_sym, {g_jnienv32_ptr, g_thiz_handle}, 10000000);

    uint32_t game_st = 0;
    g_engine.read_memory(g_game_instance + 0x27c, &game_st, 4);
    uint32_t game_vt = 0;
    g_engine.read_memory(game_st, &game_vt, 4);
    int8_t game_s = -1;
    g_engine.read_memory(game_st + 0xc, &game_s, 1);
    std::cout << "[+] Active State in StateGame: vtable=0x" << std::hex << game_vt << std::dec << ", state_id=" << (int)game_s << std::endl;
    assert(game_vt == 0x40163860);

    // Warm up 10 frames in StateGame
    for (int i = 0; i < 10; ++i) {
        g_engine.call_function(loop_sym, {g_jnienv32_ptr, g_thiz_handle}, 10000000);
    }

    // ==========================================
    // BENCHMARK 2: STATEGAME (Active Gameplay)
    // ==========================================
    std::cout << "\n>>> Profiling 100 frames in ACTIVE GAMEPLAY (StateGame) <<<" << std::endl;
    g_diag.reset();
    g_diag.set_enabled(true);
    g_gles.reset_diagnostics();

    for (int i = 0; i < 100; ++i) {
        g_diag.record_frame_start();
        // Simulate continuous hero movement on D-Pad every frame
        g_engine.call_function(touch_sym, {g_jnienv32_ptr, g_thiz_handle, 0x15, 65, 175, 0});
        g_engine.call_function(loop_sym, {g_jnienv32_ptr, g_thiz_handle}, 10000000);
    }

    hl5::PerfSnapshot game_snap = g_diag.get_snapshot(60);
    const auto& game_gles = g_gles.diagnostics();

    std::cout << "--- ACTIVE GAMEPLAY METRICS ---" << std::endl;
    std::cout << "Average Frame Time: " << game_snap.avg_frame_time_ms << " ms" << std::endl;
    std::cout << "P50 Frame Time:     " << game_snap.p50_frame_time_ms << " ms" << std::endl;
    std::cout << "P95 Frame Time:     " << game_snap.p95_frame_time_ms << " ms" << std::endl;
    std::cout << "P99 Frame Time:     " << game_snap.p99_frame_time_ms << " ms" << std::endl;
    std::cout << "Max Frame Time:     " << game_snap.max_frame_time_ms << " ms" << std::endl;
    std::cout << "Effective FPS:      " << game_snap.fps << " FPS" << std::endl;
    std::cout << "GLES Total Calls:   " << game_gles.total_calls << " (" << (game_gles.total_calls / 100.0) << " / frame)" << std::endl;
    std::cout << "glDrawArrays Calls: " << game_gles.draw_arrays_calls << " (" << (game_gles.draw_arrays_calls / 100.0) << " / frame)" << std::endl;
    std::cout << "glBindTexture Calls:" << game_gles.bind_texture_calls << " (" << (game_gles.bind_texture_calls / 100.0) << " / frame)" << std::endl;
    std::cout << "Emu Start Time:     " << game_snap.emu_start_ms << " ms / frame" << std::endl;

    std::cout << "\n=======================================================" << std::endl;
    std::cout << "COMPARISON: MAIN MENU vs ACTIVE GAMEPLAY" << std::endl;
    std::cout << "=======================================================" << std::endl;
    std::cout << "Avg Frame Time:   Menu=" << menu_snap.avg_frame_time_ms << " ms | Game=" << game_snap.avg_frame_time_ms << " ms (Ratio: " << (game_snap.avg_frame_time_ms / menu_snap.avg_frame_time_ms) << "x)" << std::endl;
    std::cout << "P50 Frame Time:   Menu=" << menu_snap.p50_frame_time_ms << " ms | Game=" << game_snap.p50_frame_time_ms << " ms" << std::endl;
    std::cout << "P95 Frame Time:   Menu=" << menu_snap.p95_frame_time_ms << " ms | Game=" << game_snap.p95_frame_time_ms << " ms" << std::endl;
    std::cout << "P99 Frame Time:   Menu=" << menu_snap.p99_frame_time_ms << " ms | Game=" << game_snap.p99_frame_time_ms << " ms" << std::endl;
    std::cout << "glDrawArrays:     Menu=" << (menu_gles.draw_arrays_calls / 100.0) << " | Game=" << (game_gles.draw_arrays_calls / 100.0) << std::endl;
    std::cout << "GLES Total Calls: Menu=" << (menu_gles.total_calls / 100.0) << " | Game=" << (game_gles.total_calls / 100.0) << std::endl;
    std::cout << "=======================================================" << std::endl;

    return 0;
}
