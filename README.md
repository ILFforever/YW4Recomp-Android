# YW4 Recomp: Android port

Work toward running [YW4 Recomp](https://github.com/ILFforever/YW4Recomp) (the Yo-kai Watch 4++ static
recompilation) on Android phones and handhelds. Same rules as the main project: no game data, no keys, no recompiler
output in this repo; players bring their own dump.

The runtime itself stays in the main repo. When the port starts changing it, the main repo comes in here as a git
submodule, and changes that help every platform (the copy path, the guest window address) go back upstream.

## What's here

- `upstream/`: the main YW4Recomp repo as a git submodule (clone with `--recurse-submodules`). The port builds its
  runtime from here; generated game code is never in either repo (each player builds it from their own dump).
- `docs/guest-window-plan.md`: moving the game's memory range lower on Android (runtime-only change).
- `docs/gpu-memory-plan.md`: how GPU memory works on Android (small windows of GPU memory at the game's address).
- `probe/`: a test app that checks a device before any port work: the guest memory layout, the GPU's Vulkan
  features, and whether GPU memory can sit at a guest address. See `probe/README.md` for how to build it and the
  results so far.

## Target devices

Android handhelds and phones, 64-bit Android only, 8 GB of RAM or more (6 GB maybe, with a low-memory mode).
Most handhelds use Snapdragon chips (Adreno GPUs); some Anbernic models use Mali.
