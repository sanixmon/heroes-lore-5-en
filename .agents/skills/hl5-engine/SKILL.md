---
name: hl5-engine
description: Use for Heroes Lore 5 ARM32 emulation, Android runner, JNI bridge, VFS, GLES rendering, state machine, translation, or reverse engineering on the hl5-en project.
---

# Heroes Lore 5 — ARM32 Android Engine Emulation & Localization

Reference for working on the `hl5-en` project: an ARM32 mobile ARPG (`co.kr.eamobile.HeroesLore5`, MIDAS engine) running via Unicorn CPU emulation on an AArch64 Android host, with full English localization.

## Project layout

```
hl5-en/
├── apktool_modern/          # Decompiled APK (smali, assets, lib/armeabi/libHeroesLore5.so)
├── android/app/src/main/
│   ├── cpp/                 # C++17 AArch64 host bridge (NDK r25b)
│   │   ├── native_runner.cpp       # JNI entry, JNI bridge vtable, boot sequence, frame loop
│   │   ├── arm32_native_engine.cpp # Unicorn wrapper, libc hooks, trampolines
│   │   ├── arm32_elf_loader.cpp    # ELF32 loader with GOT/PLT relocation
│   │   ├── jni_bridge_core.cpp     # TypedHandleTable, GuestAddressSpace
│   │   ├── gles_bridge.cpp         # GLES 1.1 hook bridge (glDrawArrays, glBindTexture…)
│   │   ├── vfs_adapter.cpp         # VFS file descriptor bridge (dup/fdopen/fread/fseek)
│   │   └── third_party/unicorn/    # Static libunicorn.a (ARM32 target)
│   ├── java/.../MainActivity.java  # GLSurfaceView lifecycle, touch dispatch
│   └── assets/                     # libHeroesLore5.so + data.vfs.mp3
├── poc/                     # Python prototype (mirrors C++ bridge)
│   ├── arm32_execution_engine.py   # Unicorn ARM32 engine wrapper
│   ├── jni_bridge.py               # JNI vtable, startup sequence, invoke_* methods
│   └── vfs_adapter.py              # VFS stream bridge
├── tests/                   # Regression suite
│   ├── test_save_load_and_gameplay.py  # Full boot → gameplay transition
│   ├── test_startup_sequence.py        # 7-stage startup verification
│   ├── test_jni_bridge.py              # JNI bridge unit tests
│   └── native_arm64_test.cpp           # C++ integration test
├── tools/                   # Build & translation tools
│   ├── hl5_vfs.py           # VFS pack/unpack/verify
│   ├── hl5_formats.py       # CSV .dat and .scn codec
│   ├── extract_strings.py   # String extraction
│   ├── validate_translations.py  # Buffer overflow + BFont validation
│   └── build_apk.py         # Full APK builder
├── translations/            # English translation catalog (15,243 slots)
├── build_apk.sh             # NDK compile + package + sign
└── PLAN.md                  # Master specification
```

## Architecture: cross-bitness emulation

The guest binary `libHeroesLore5.so` is ARM32 (armeabi). The host Android device is AArch64. Unicorn Engine emulates ARM32 instructions inside the AArch64 process.

```
┌──────────────────────────────────────────┐
│ Android AArch64 Process (Java + C++)     │
│  ┌────────────────────────────────────┐  │
│  │ Unicorn ARM32 CPU (uc_emu_start)  │  │
│  │  ┌────────────────────────────┐   │  │
│  │  │ libHeroesLore5.so guest    │   │  │
│  │  │ (loaded at 0x40000000)     │   │  │
│  │  └─────┬──────────────────────┘   │  │
│  │        │ PLT/GOT calls            │  │
│  │        ▼                          │  │
│  │  Trampoline Region (0x30000000)   │  │
│  │  → on_code_hook dispatches to:    │  │
│  │    • libc hooks (malloc, memcpy…) │  │
│  │    • JNI vtable (FindClass…)      │  │
│  │    • VFS bridge (fread, fseek…)   │  │
│  │    • GLES bridge (glDrawArrays…)  │  │
│  └────────────────────────────────────┘  │
│                                          │
│  Host GLES 1.1 driver (real GPU)         │
│  Host file I/O (data.vfs.mp3)            │
└──────────────────────────────────────────┘
```

## Memory map

| Region | Address | Size | Purpose |
|---|---|---|---|
| Trampoline | `0x30000000` | 64 KB | Host hook stubs (8 bytes each: address triggers `on_code_hook`) |
| Code/Data | `0x40000000` | ~2 MB | `libHeroesLore5.so` `.text`, `.data`, `.bss`, `.got`, `.plt` |
| Heap | `0x50000000` | grows up | `allocate_heap()`: malloc, JNI strings, vtables |
| Stack | `0x70000000` | 128 KB | ARM32 stack (grows down from `0x70020000 - 0x1000`) |

## Critical global addresses

- **`0x40164368`**: Pointer to `CGame` singleton (set after `nativeStartApp`)
- **`CGame + 0x27c`**: Pointer to current `BaseState` object
- **`BaseState + 0x0c`**: `state_id` (int8): 0=CheckEvent, 1=Game, 2=DrawLogo, 3=Title, 4=MainMenu
- **`BaseState + 0x0d`**: `substate_id` (int8)
- **`BaseState + 0x14`**: `popup_id` (int8)
- **`CGame + 0xe1`**: `req_state` (written by `BaseState::StateMgr`)
- **`CGame + 0xe2`**: `req_substate`
- **`KernelManager + 0x540`**: internal storage path pointer
- **`KernelManager + 0x544`**: external storage path pointer
- **`KernelManager + 0x624`**: screen width (uint32)
- **`KernelManager + 0x628`**: screen height (uint32)
- **`KernelManager + 0x658`**: primaryScreen texture pointer

## Boot sequence (7 stages)

The authentic startup mirrors `CletEntry.smali`. Each stage calls a JNI export with proper `JNIEnv*` and `jobject thiz`:

1. **`nativeInitKernel(env, thiz)`** → `AndroidService::makeInstance(env)`, caches 50+ Java static method IDs via `GetStaticMethodID`
2. **`nativeInitDisplay(env, thiz, 800, 480, 5,6,5,0, 400,240, 0,0, 0, mag=2.0f, 0,0, 0,0)`** → creates `MIDASKernelManager` singleton, calls `init2DScreen()` + `createTextures()`
3. **`nativeInitFileStorage(env, thiz, intPath, extPath)`** → sets storage directory pointers at `km+0x540`, `km+0x544`
4. **`nativeInitVFS(env, thiz, fdObj, 0, offsetLow, offsetHigh, lenLow, lenHigh)`** → opens `data.vfs.mp3` via VFS adapter, registers with `MIDASKernelManager`
5. **`nativeInitAudioConfiguration(env, thiz, 202400)`** → audio threshold
6. **`nativeStartApp(env, thiz)`** → `startClet(0, 0)`, creates `CGame`, enters `State 0` (CheckEvent), timeout 30s
7. **Read `[0x40164368]`** → verify CGame pointer is set

## JNI bridge vtable

The guest expects a 32-bit `JNIEnv*` pointing to a `JNINativeInterface` table. Required slots:

| Offset | Function | Behavior |
|---|---|---|
| `0x10` | `GetVersion` | Returns `0x00010006` (JNI 1.6) |
| `0x18` | `FindClass` | Allocates LOCAL_REF handle with class name |
| `0x54` | `NewGlobalRef` | Promotes to GLOBAL_REF |
| `0x58` | `DeleteGlobalRef` | Marks invalid |
| `0x5C` | `DeleteLocalRef` | Marks invalid |
| `0x178` | `GetFieldID` | Returns FIELD_ID handle |
| `0x190` | `GetIntField` | Returns `fd` value for FileDescriptor objects |
| `0x1C4` | `GetStaticMethodID` | Returns METHOD_ID handle (stores `class|name|sig`) |
| `0x1CC` | `CallStaticObjectMethodV` | va_list dispatch |
| `0x1D4` | `CallStaticObjectMethod` | Variadic dispatch |
| `0x1EC` | `CallStaticIntMethod` | Returns int from Java stub |
| `0x204` | `CallStaticVoidMethod` | Fire-and-forget |
| `0x208` | `CallStaticIntMethodV` | va_list int dispatch |
| `0x214` | `CallStaticLongMethodV` | va_list long dispatch |
| `0x238` | `CallStaticVoidMethodV` | va_list void dispatch |
| `0x294` | `NewStringUTF` | Allocates string handle |
| `0x29C` | `NewStringUTF` (secondary) | Same, alternate call path |
| `0x2A4` | `GetStringUTFChars` | Returns guest pointer to UTF-8 bytes |
| `0x2A8` | `ReleaseStringUTFChars` | No-op |
| `0x36C` | `GetJavaVM` | Writes `g_javavm32_ptr` to output |

JavaVM vtable slot `0x18` = `GetEnv` (writes `g_jnienv32_ptr`).

## Required Java method stubs

The guest calls these via `CallStatic*Method*` during `nativeInitKernel`:

| Class | Method | Signature | Return |
|---|---|---|---|
| `co/kr/eamobile/CletEntry` | `getUniqueNumberFromStrings` | `(Ljava/lang/String;)I` | Monotonic asset name → int map |
| `co/kr/eamobile/CletEntry` | `getUniqueAssetNameFromID` | `(I)Ljava/lang/String;` | Reverse lookup int → name |
| `co/kr/eamobile/CletEntry` | `getMin` | `()Ljava/lang/String;` | `"01000000000"` (IMEI stub) |
| `co/kr/eamobile/CletEntry` | `freeMemory` | `()I` | `67108864` (64 MB) |
| `co/kr/eamobile/CletEntry` | `totalMemory` | `()I` | `134217728` (128 MB) |
| `co/kr/eamobile/CletEntry` | `isNetworkAvailable` | `()I` | `0` (offline) |

## VFS bridge

`data.vfs.mp3` (16,452,042 bytes) is a flat archive of 2,189 entries:
```
[djb2_hash:u32][size:u32][payload:u8[size]]
```
DJB2: `init=5381`, `h = h*33 + c`, path stripped of leading `/` or `\`.

The VFS adapter intercepts guest libc calls (`dup` → `fdopen` → `fseek`/`fread` → `fclose`) and maps them to the host file descriptor opened on `data.vfs.mp3`.

## GLES bridge

Guest calls GLES 1.1 functions (`glDrawArrays`, `glBindTexture`, `glTexImage2D`, `glVertexPointer`, `glTexCoordPointer`, `glOrthof`, etc.) which are intercepted by trampolines and forwarded to the host GPU's real GLES driver via `dlopen("libGLESv1_CM.so")`.

Key rendering path: `MIDASKernelManager::updateScreen()` → `primaryScreen.draw()` → `glDrawArrays(GL_TRIANGLE_STRIP, 0, 4)`.

## State machine

```
State 0: CheckEvent → network timeouts → State 1: UserLogReg → State 2: DrawLogo
  → State 2 Sub0: GRAC Rating → Sub1: EA Logo → Sub2: litfrozen Logo
  → State 3: Title Screen → State 4: Main Menu
  → State 5: Slot Select → State 1 (StateGame): In-Game
```

Touch dispatch: Android `MotionEvent` → map to 400×240 virtual coords → `nativeTouchHandleEvent(env, thiz, type, x, y, id)`. Types: `0x13`=Down, `0x14`=Up, `0x15`=Move.

## ARM32 EABI conventions

- **double return**: R0 (low 32 bits) + R1 (high 32 bits). The `pow` hook must write R1 explicitly via `uc_reg_write`.
- **Function args**: R0–R3 + stack. `call_function()` handles push.
- **jlong args**: Passed as `(low32, high32)` pair, R3 may be alignment padding.

## Localization specifics

- **BFont escape patch**: Byte at SO offset `0x157965` changed from `0x27` (`'`) to `0x7E` (`~`). Without this, apostrophes disappear and turn text yellow.
- **Buffer limits**: Strictly enforced per-field (e.g., `item_name` max 20B, `quest_desc` max 199B, `enemy_name` max 19B). See `PLAN.md` §3 table.
- **VFS manifest**: Entry `[2187]` (hash `0xbc909d54`) contains all 2,188 filenames for reverse lookup.

## Build

```bash
# NDK compile + APK package + sign:
bash build_apk.sh

# Python tests (no device needed):
python3 -m unittest tests.test_jni_bridge tests.test_save_load_and_gameplay -v
```

NDK toolchain: `aarch64-linux-android26-clang++` with `-static-libstdc++`, `-Wl,-z,max-page-size=16384` (16KB page alignment for Android 14+).

## Known pitfalls

- **glibc vs Bionic**: The native SO must link against Android Bionic (`libc.so`, `libm.so`, `liblog.so`, `libdl.so`), never glibc (`libc.so.6`). Force-close on `dlopen` otherwise.
- **GLES 1.1 absence**: Modern 64-bit Android may lack `libGLESv1_CM.so`. The bridge falls back gracefully with `gles1_supported_ = false`.
- **nativeLoop args**: Must pass `(g_jnienv32_ptr, g_thiz_handle)`, not `(0, 0)`. The loop function reads JNIEnv for Java callbacks.
- **VFS STORED compression**: `data.vfs.mp3` must be ZIP_STORED (compression=0) in the APK. `AssetManager.openFd()` fails on compressed assets.
- **`__errno` hook**: Guest code calls `__errno()` expecting a pointer to a 4-byte errno variable. Must return a stable guest address.
- **`strdup` hook**: Not in default libc hooks; guest uses it during VFS path resolution.
