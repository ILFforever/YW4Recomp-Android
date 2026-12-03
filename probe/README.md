# Android probe

A small test app that answers "can the runtime work on this Android device?" before any port work starts. It runs no
game code and needs no game files. Install it, open it, and the first lines give a verdict; Copy/Share send the full
report.

What it checks:
- **Memory layout** (`probe.c`): can the 32 GiB guest range (`runtime/include/yw4load.h`) be reserved? At today's
  address `0x7000000000`, trimmed to 24 GiB, and moved lower (`0x1000000000`, `0x2000000000`, `0x4000000000`). Lists
  what Android already has in the range and the big free gaps.
- **GPU features** (`gpu_probe.c`): every Vulkan feature and extension `runtime/src/window.c` enables, split into
  "needed today" (host memory import, BC textures, dynamic rendering) and "used when present"; each BC format; heaps.
- **GPU memory at a fixed address** (`vk_share.c`): can Vulkan memory be placed at a guest address (so a game pool
  *is* GPU memory, the way around a missing `VK_EXT_external_memory_host`)? Tries mremap, dma-buf and opaque fd,
  checks a GPU round trip, measures CPU speed on that memory.

## If it crashes

Every step is written to `files/journal.txt` as it runs. Open the app again after a crash: it names the step that
crashed (with that step's last output lines), skips it from then on, and runs the rest. "Forget crashes" clears the
skip list and runs everything again.

## Build

Needs the Android SDK with NDK 27.0.12077973 and build-tools 35.0.0, and Android Studio's JDK (paths at the top of
`build.sh`). No Gradle.

```
sh android/probe/build.sh
```

Output: `android/probe/out/yw4probe.apk` (arm64-v8a + x86_64) and plain executables `out/probe-<abi>` for `adb shell`.

## Results so far (2026-12-03)

| Device | Memory layout | GPU | GPU memory at a fixed address |
|---|---|---|---|
| Emulator (x86_64, 47-bit) | all fit | host GPU passed through, not meaningful | mremap works |
| Xiaomi 2304FPN6DC, Snapdragon 8 Gen 2 / Adreno 740, 16 GB, 39-bit | 32 GiB at `0x70..` clashes (Android from ~`0x7772..`); 24 GiB trimmed and all lower windows fit | everything except host memory import (and the optional conditional rendering, memory budget) | v4: none. **v5.1: three ways work** (GPU round trip OK, no cache syncing needed, CPU read speed same as normal memory): AHardwareBuffer dma-buf fd mmapped at the address, AHardwareBuffer_lock mapping moved with mremap, opaque fd export (dedicated allocation) mmapped at the address. Moving the driver's own mapping still fails (EINVAL on `/dev/kgsl-3d0`). v6 size ladder: AHardwareBuffer up to 384 MiB works, 512 MiB and up crash the app; opaque fd export works up to the driver's 1024 MiB limit. Mapped through our own mmap, opaque fd memory reads as fast as normal memory even though Vulkan calls the type uncached |

Emulator results say little: it has a 47-bit address space and uses the PC's GPU.
