# Heroes Lore 5 — Physical Device Performance Testing Guide

This guide details exact procedures for installing, launching, profiling, and collecting real-device performance diagnostics for Heroes Lore 5 (`co.kr.eamobile.hl5.runner`) on physical Android hardware.

---

## 1. Prerequisites and Package Details

* **Target ABI**: `arm64-v8a` (64-bit ARM Android host)
* **Package Name**: `co.kr.eamobile.hl5.runner`
* **Main Activity**: `co.kr.eamobile.hl5.runner.MainActivity`
* **Local APK Path**: `android/app/build/outputs/apk/hl5-runner-arm64-v8a.apk`
* **Android Minimum API**: API 26 (Android 8.0 Oreo)
* **Android Target API**: API 34 (Android 14)
* **Page Alignment**: 16 KB segment aligned (`-Wl,-z,max-page-size=16384`)

---

## 2. Installation and Verification

Connect a physical Android device via USB with USB Debugging enabled:

```bash
# 1. Verify device connection
adb devices -l

# 2. Build the latest signed APK
bash build_apk.sh

# 3. Install onto physical device
adb install -r android/app/build/outputs/apk/hl5-runner-arm64-v8a.apk

# 4. Verify package installation
adb shell pm list packages | grep co.kr.eamobile.hl5.runner
```

---

## 3. Launching with Performance Diagnostics

### A. Standard Launch (Diagnostics Disabled)
Normal release/gameplay mode with zero diagnostic overhead:
```bash
adb shell am start -n co.kr.eamobile.hl5.runner/.MainActivity
```

### B. Launch with Real-Time Performance Diagnostics (Opt-In)
Enables the internal 1024-sample ring buffer, periodic logcat metrics, and HUD stats:
```bash
adb shell am start -n co.kr.eamobile.hl5.runner/.MainActivity --ez diag true
```

### C. Launch with Configurable Frame Pacing
Test thermal behavior and frame stability across different frame rate caps:
```bash
# 60 FPS Cap (Default standard mobile target)
adb shell am start -n co.kr.eamobile.hl5.runner/.MainActivity --ez diag true --ei targetFps 60

# 30 FPS Cap (Low-end thermal / battery saver target)
adb shell am start -n co.kr.eamobile.hl5.runner/.MainActivity --ez diag true --ei targetFps 30

# Uncapped (0 = unlimited, testing raw maximum CPU emulation throughput)
adb shell am start -n co.kr.eamobile.hl5.runner/.MainActivity --ez diag true --ei targetFps 0
```

### D. Interactive HUD Toggle
When running on the device:
* **Single Tap on HUD**: Toggles diagnostics mode on/off in real-time.
* **Long Press on HUD**: Hides the overlay text completely.
* **Tap Aspect Ratio Button (top-left)**: Toggles between 5:3 Pillarbox and Fullscreen Stretch.

---

## 4. Capturing Performance Logs

### Live Diagnostics Stream
Clear buffer and monitor periodic 5-second window summaries emitted by `HL5_PerfDiag`:
```bash
adb logcat -c
adb logcat -s HL5_PerfDiag:I HL5_NativeRunner:I
```

### Example Structured Output
```
I/HL5_PerfDiag: HL5_PERF: 300 frames in 5.01s (59.9 FPS) | Avg: 16.69ms | Min/Max: 14.21/21.40ms | >16.6ms: 12 (4.0%) | >33.3ms: 0 (0.0%) | RSS: 84210KB
```

Fields reported every 300 frames (~5 seconds at 60 FPS):
* **Frames & Duration**: Actual frames presented and window wall time.
* **FPS**: True displayed frame rate.
* **Avg / Min / Max**: Frame times in milliseconds.
* **>16.6ms**: Count and percentage of frames missing 60 FPS target.
* **>33.3ms**: Count and percentage of frames missing 30 FPS target (severe stutter).
* **RSS**: Resident Set Size of the process in KB from `/proc/self/statm`.

---

## 5. Measuring CPU and Memory Metrics

### Memory Breakdown (dumpsys meminfo)
Collect detailed PSS, Private Dirty, Native Heap, and Graphics memory:
```bash
adb shell dumpsys meminfo co.kr.eamobile.hl5.runner
```

Key indicators:
* `Native Heap`: Total C++ / Unicorn / GLES heap allocations.
* `Dalvik Heap`: Android ART Java runtime allocations.
* `TOTAL PSS`: Proportional Set Size in RAM.

### Process CPU Utilization (top)
Monitor CPU load on the big/LITTLE cores:
```bash
adb shell top -b -n 1 | grep co.kr.eamobile.hl5.runner
```

### Thermal Status
Check device thermal throttling state before and after extended play:
```bash
adb shell dumpsys thermalservice
```

---

## 6. Repeatable Gameplay Benchmark Workload

To ensure valid comparative benchmarks between builds:

1. **Cold Launch**:
   ```bash
   adb shell am force-stop co.kr.eamobile.hl5.runner
   adb shell am start -n co.kr.eamobile.hl5.runner/.MainActivity --ez diag true --ei targetFps 60
   ```
2. **Boot Stage**: Wait ~2 seconds for Title Screen. Tap screen at `(200, 120)` to enter Main Menu.
3. **New Game Transition**:
   * Tap `Start Game` (Class 0: Warrior).
   * Confirm popup -> transition into `StateGame`.
4. **Active Movement Workload (60 seconds)**:
   * Move hero in a continuous rectangular path using the virtual D-Pad.
   * Press attack button every 3 seconds.
5. **Collection**:
   * Collect logcat output for the 60-second window:
   ```bash
   adb logcat -d -s HL5_PerfDiag:I > /tmp/hl5_perf_run.log
   ```

---

## 7. Comparative Metrics Template

| Benchmark Metric | Baseline Build | Optimized Build | Difference (%) |
|---|---|---|---|
| **Average Frame Time** | `__ ms` | `__ ms` | `__ %` |
| **P50 Frame Time** | `__ ms` | `__ ms` | `__ %` |
| **P95 Frame Time** | `__ ms` | `__ ms` | `__ %` |
| **P99 Frame Time (Tail)** | `__ ms` | `__ ms` | `__ %` |
| **Frames > 16.67ms (%)** | `__ %` | `__ %` | `__ %` |
| **Frames > 33.33ms (%)** | `__ %` | `__ %` | `__ %` |
| **Peak RSS Memory** | `__ MB` | `__ MB` | `__ %` |
| **Native Heap Allocated** | `__ MB` | `__ MB` | `__ %` |
| **Average CPU Load** | `__ %` | `__ %` | `__ %` |
| **Thermal Status** | `None/Light` | `None/Light` | `Stable` |
