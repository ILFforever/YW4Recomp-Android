# 0001 — Android code lives in this repo until the port is finished

<!-- decision
state: decided
date: 2026-12-03
replaces: the main repo's `android` branch (2026-12-03, morning)
code: patches/upstream/, app/prepare-src.sh, app/build.sh, .gitmodules
-->

Status: decided by the owner 2026-12-03. Built the same day.

## TLDR

All Android work, including changes to the shared runtime, stays in this repo while the port is in progress. The
main repo (YW4Recomp) gets nothing from the port for now: no `android` branch, no commits on master. When the port
is finished, the owner decides whether and how its runtime changes go back into the main repo.

## Why

The port changes the runtime in ways that only matter on Android (the guest memory window, the draw path without
host memory import, robust access defaults, Adreno workarounds). Keeping them on a branch of the main repo mixed
an experimental port into the shipping project: the branch had to be kept in step with master, and it was easy to
push Android work to the main repo by accident. A separate repo keeps the main project clean until the port is ready.

## How it works

- `upstream/` is the main repo as a git submodule, pinned to a commit of its **master** (`.gitmodules` follows
  master). It is never edited here.
- `patches/upstream/*.patch` are this repo's runtime changes, as `git format-patch` files, applied in order.
- `app/prepare-src.sh` makes `work/src`: a git worktree of `upstream/` at the pinned commit with the patches
  applied by `git am`. It redoes this only when the pin or a patch changes. `app/build.sh` runs it and builds the
  runtime and the game code from `work/src`, never from `upstream/`.
- Changing the runtime: edit and commit in `work/src`, then export the commits back into `patches/upstream/`
  (`git -C work/src format-patch -o ../../patches/upstream <pin>..HEAD`, after removing the old files). Uncommitted
  edits in `work/src` are lost the next time it is redone.
- Moving to a newer main repo: check out the new master commit in `upstream/`, run `app/prepare-src.sh`, fix any
  patch that no longer applies, regenerate the game code (`python -m recomp.translate` in `work/src`) if the
  recompiler changed, rebuild.

## What moved here

The seven commits of the former `android` branch (main repo, deleted 2026-12-03), now `patches/upstream/0001`–`0007`:
the Android arm64 build and movable guest window, the draw path without host memory import, robust buffer and image
access on Android, landscape without pre-rotation, `YW4_SHADOW_LEAVE_OUT`, and the depth-bounds fix for the Adreno
GPU reset with our shadow pass. They applied cleanly on master `2544cc6`.

Fixes that would help every platform (the depth-bounds re-set is one) also wait for the end-of-port decision; they
are noted in the patch messages.

## Later

When the port is finished, the owner decides between: merging the patches into the main repo's master (with switches
so PC behaviour does not change), keeping Android as its own project that tracks the main repo, or something else.
