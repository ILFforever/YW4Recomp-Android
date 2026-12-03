# Moving the guest memory window on Android (2026-12-03)

## TLDR

On a 39-bit arm64 phone, Android's own libraries sit in the top of today's guest window (`0x7000000000` -
`0x7800000000`, from ~`0x7772...` up). The same 32 GiB at `0x1000000000` was free in every probe run. The recompiled
game code does not hard-code guest addresses, so moving the window is a runtime change only.

## What fixes the addresses today

- `runtime/include/yw4load.h`: `YW4_GUEST_LO/HI`, stacks, thread-local regions, host callbacks, heap, alias region:
  all literal `0x7...` values.
- The module table in the generated `image_info.c`: each module's preferred base (`main` `0x7100000000`, `sdk` right
  after), written by `recomp/translate.py` (`preferred = 0x7100000000 ...`). The loader treats it as a preference and
  relocates (RELATIVE and symbolic relocations, `loader.c`), so a different base works as long as the loader is told.
- `runtime/src/hle_os.c` has its own `HEAP_BASE 0x7200000000` (old native sdk code, unused since the sdk is
  recompiled; to check before relying on that).
- The kernel reports the regions to the game through `svcGetInfo` (`kernel.c`: alias, heap, ASLR, stack regions), all
  from the `yw4load.h` values, so the game follows whatever they are.

## Checked in the generated code (2026-12-03)

Literals that look like `0x70...`-`0x75...` addresses in `work/recomp/*.c` are `MOVK` halves of constants
(`... & 0xffffffffffff | 0x73b7000000000000`, `0x750000000000`): data values, not guest addresses. Addresses the game
uses come from the kernel's answers and from module bases (`yw4_image_base`, `yw4_sdk_base`) at run time.

## Plan

One build-time value, `YW4_GUEST_BASE` (default `0x7000000000`, Android `0x1000000000`). Every region in `yw4load.h`
becomes `YW4_GUEST_BASE + offset`; the loader adds `YW4_GUEST_BASE - 0x7000000000` to each module's preferred base.
PC builds keep the same addresses, so nothing changes there. This goes upstream as one small commit.

Still the game's own assumption to respect: everything stays below 2^39 (the Switch's 39-bit space). `0x1000000000`
+ 32 GiB = `0x1800000000` does.
