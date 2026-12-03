# GPU memory on Android: the plan (2026-12-03)

## TLDR

The PC runtime no longer shares the game's big memory pools with the GPU (main repo, decision 0091, the default since
game 2.4.0). What the GPU reads is copied into buffers the runtime owns. Only a few small windows still need the GPU to
use the game's own memory in place: 3-8 windows of 64 KiB, 40-488 KiB in all. On Android those windows can be
GPU memory placed at the game's address, which the probe showed works on an Adreno 740. So the 1.4 GB pools never
need to be GPU memory, and the chunk size limit (a 1 GiB AHardwareBuffer crashed the app) doesn't matter for this.

## What still uses the game's memory in place (from 0091, measured on PC)

- **Storage buffers:** three 4-byte ones near the end of a pool (the brightness shaders). The GPU may write them.
- **Occlusion counts:** the GPU writes them into a ring of 64 KiB blocks in the game's memory
  (`vkCmdCopyQueryPoolResults`, `gpu_query.c`).

On PC these are "small imports" (`gpu_buffer_at`, `gpu.c`): 64 KiB around the request, imported with
`VK_EXT_external_memory_host`. Logged as `yw4: gpu: small import ...`. At 1,024 imports it stops with a log line.

## Android version of a small import

1. Allocate GPU memory for the 64 KiB window: an AHardwareBuffer BLOB (CPU often + GPU data), or an exportable opaque
   fd allocation (dedicated). Both worked in probe v5.1.
2. Copy the window's current bytes into it (through a temporary mapping).
3. `mmap` its dma-buf fd `MAP_SHARED | MAP_FIXED` over the window's guest address. From then on the game's CPU and the
   GPU use the same pages. Probe v5.1: GPU round trip right without cache syncing; CPU reads as fast as normal memory.
4. Import the same memory into Vulkan and bind it where `gpu_buffer_at` binds the import today.

Open points:
- **Overlapping windows.** On PC two imports may overlap. On Android a page can belong to only one GPU allocation, so
  a request that spans two windows needs one window covering both (copy, map over, retire the old ones).
- **The race in step 2-3.** Another game thread could write the window between the copy and the remap. Windows are
  made when a draw first binds them; doing it under the GPU lock with the game's threads in their usual places may be
  enough. To check.
- **Heap bookkeeping.** The heap is reserved up front and committed as it grows (`loader.c`); a window mapped over
  it must stay "committed" in its page map and must not be decommitted under the GPU.

## Size limits (probe v6, Adreno 740)

- AHardwareBuffer: up to 384 MiB works; 512 MiB and more **crash the app** (not an error code), so never ask for
  more than 256-384 MiB in one.
- Opaque fd export: works up to the driver's 1024 MiB limit (allocation 34-212 ms).
- Neither matters much: the windows are 64 KiB, and the copy path's own staging and upload buffers don't need a fixed
  address at all, so they use plain Vulkan memory (type 6, cached, as fast as normal memory for the CPU).
- Prefer opaque fd for the windows: no crash risk, and through our own `mmap` it reads as fast as normal memory even
  though Vulkan calls its type uncached. AHardwareBuffer is the fallback for drivers without the fd export.

## Still to settle on the device

- That the copy path's cost on a phone CPU is acceptable (on PC: about 0.5 ms a frame on the GPU worker in the busy
  town).
