# YW4 Recomp: Android port

Work toward running [YW4 Recomp](https://github.com/ILFforever/YW4Recomp) (the Yo-kai Watch 4++ static
recompilation) on Android phones and handhelds. Same rules as the main project: no game data, no keys, no recompiler
output in this repo; players bring their own dump.

The main repo comes in here as a git submodule, untouched. Every Android change, runtime changes included, lives in
this repo until the port is finished; then the owner decides whether they go back into the main repo
([decision 0001](docs/decisions/0001-android-code-in-this-repo.md)).

## What's here

- `upstream/`: the main YW4Recomp repo as a git submodule (clone with `--recurse-submodules`), pinned to a commit of
  its master. Never edited here.
- `patches/upstream/`: the port's changes to the main repo's runtime, applied on top of `upstream/` into `work/src`
  by `app/prepare-src.sh` (`app/build.sh` runs it). Generated game code is never in either repo (each player builds
  it from their own dump).
- `app/`: the Android app (entry point, touch controls), `build.sh` (APK, `ABI=x86_64` for the emulator),
  `push-data.sh` (game files to a device) and `scene.sh` (an automated test run on a device).
- `docs/guest-window-plan.md`: moving the game's memory range lower on Android (runtime-only change).
- `docs/gpu-memory-plan.md`: how GPU memory works on Android (small windows of GPU memory at the game's address).
- `probe/`: a test app that checks a device before any port work: the guest memory layout, the GPU's Vulkan
  features, and whether GPU memory can sit at a guest address. See `probe/README.md` for how to build it and the
  results so far.

## Target devices

Android handhelds and phones, 64-bit Android only, 8 GB of RAM or more (6 GB maybe, with a low-memory mode).
Most handhelds use Snapdragon chips (Adreno GPUs); some Anbernic models use Mali.

## Status (2026-12-03)

The game runs on an Android phone (Snapdragon 8 Gen 2, Adreno 740): it boots in under 4 seconds and the title screen
draws at 60 frames/s. Built with `app/build.sh`, game files copied with `app/push-data.sh`. The runtime changes are
`patches/upstream/`. Touch controls, landscape and the FPS display work; in the house 30 fps (game 23 ms, GPU 27 ms).
Our shadow pass no longer hangs the Adreno GPU outdoors (2026-12-03: 30 fps in the bamboo forest with our passes).
The flat green shapes on the river banks are gone too (a small depth nudge on one ground program, patch 0008): the
forest now looks as on PC. Not done: a way for players to build their own APK.

