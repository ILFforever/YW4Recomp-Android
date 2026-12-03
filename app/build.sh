#!/bin/bash
# Builds the YW4 Recomp Android app (arm64) without Gradle, like probe/build.sh.
# ABI=x86_64 bash app/build.sh builds for the x86_64 emulator instead (own object folders, yw4recomp-x86_64.apk).
#
# Inputs (none of them in git):
#   work/up/recomp/           the player's generated game code, made from work/src so it matches the runtime:
#                             upstream/config.local.toml (work_dir = work/up, copied into work/src) +
#                             `python -m recomp.translate` in work/src
#   work/deps/sdl3-android/   SDL 3.4.18 for Android: lib/$ABI/libSDL3.so, include/, java/
# The runtime is work/src: upstream/ (the main repo as a submodule, pinned to a master commit) with patches/upstream
# applied (app/prepare-src.sh, decision 0001).
#
# The APK contains code derived from the player's own game: it is for that player's own device only. Never upload it.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
if command -v cygpath >/dev/null; then  # Git Bash: C:/... paths, which the Windows tools (clang, aapt2) understand
    HERE="$(cygpath -m "$HERE")"
    ROOT="$(cygpath -m "$ROOT")"
fi
bash "$HERE/prepare-src.sh"  # work/src: upstream/ + patches/upstream (decision 0001)
UP="$ROOT/work/src"
W="$ROOT/work"
GEN="$W/up"  # upstream's work_dir
SDK="$LOCALAPPDATA/Android/Sdk"
NDK="$SDK/ndk/30.0.16248370"
T="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin"
B="$SDK/build-tools/35.0.0"
JAR="$SDK/platforms/android-35/android.jar"
export JAVA_HOME="${JAVA_HOME:-C:/Program Files/Android/Android Studio/jbr}"
SDL="$W/deps/sdl3-android"
ABI="${ABI:-arm64-v8a}"
CC="$T/clang.exe"
if [ "$ABI" = "x86_64" ]; then  # the emulator: SSE4.2 like the PC build's baseline
    TARGET=(--target=x86_64-linux-android29 -msse4.2)
    SUF="-x86_64"; LIBCXX=x86_64-linux-android
else
    TARGET=(--target=aarch64-linux-android29 -march=armv8.2-a)
    SUF=""; LIBCXX=aarch64-linux-android
fi
OUT="$W/build/app$SUF"
OBJ="$W/build/obj-runtime$SUF"
GAMEOBJ_DIR="$W/build/obj-game$SUF"
CFLAGS=(-std=c11 -O2 -ffp-contract=off -D_GNU_SOURCE -Wall -Wno-unused-label -fPIC)
INC=(-I"$UP/runtime/include" -I"$GEN/recomp" -I"$UP/third_party/vulkan/include" -I"$UP/third_party/stb" -I"$SDL/include")

mkdir -p "$OUT/lib/$ABI" "$OBJ/musl" "$OUT/classes" "$OUT/dex" "$GAMEOBJ_DIR"
[ -f "$GEN/recomp/image_info.c" ] || { echo "no generated game code in $GEN/recomp: run python -m recomp.translate in work/src" >&2; exit 1; }

# 0. the small generated sources recomp.build makes (version, the DLC table, the shortcut wheel's icons)
(cd "$UP" && python -c "
from recomp import build
from tools.yw4 import config
cfg = config.load()
for f in (build.version_source, build.dlc_source, build.wheel_icons_source):
    print(f(cfg))")

# 1. runtime (upstream/runtime/src/*.c; the .cpp files are NVIDIA Streamline glue, PC only) + the Android entry
n=0
for src in "$UP"/runtime/src/*.c "$UP"/runtime/src/*.cpp "$GEN/build/version.c" "$GEN/build/dlc_known.c" \
           "$GEN/build/wheel_icons.c" "$HERE"/src/*.c; do
    name=$(basename "${src%.*}")
    o="$OBJ/$name.o"
    if [ ! -f "$o" ] || [ "$src" -nt "$o" ] || [ "$UP/runtime/include" -nt "$o" ]; then
        extra=()
        [ "$name" = "main" ] && extra=(-Dmain=yw4_main)
        if [ "${src##*.}" = "cpp" ]; then  # as recomp.build: no exceptions or RTTI, so no C++ runtime library
            "$CC" "${TARGET[@]}" -x c++ -c -std=c++17 -O2 -ffp-contract=off -Wall -fno-exceptions -fno-rtti -fPIC \
                "${INC[@]}" "$src" -o "$o"
        else
            "$CC" "${TARGET[@]}" -c "${CFLAGS[@]}" "${extra[@]}" "${INC[@]}" "$src" -o "$o"
        fi
        n=$((n + 1))
    fi
done
echo "runtime: $n file(s) compiled"

# 2. musl's math (decision 0013), with the flags its results were checked with
MUSL="$UP/third_party/musl"
n=0
for src in "$MUSL"/src/math/*.c; do
    o="$OBJ/musl/$(basename "$src" .c).o"
    if [ ! -f "$o" ] || [ "$src" -nt "$o" ]; then
        "$CC" "${TARGET[@]}" -c -fPIC -std=c99 -O2 -ffp-contract=off -fno-builtin -frounding-math \
            -include "$MUSL/yw4/glue.h" -I"$MUSL/yw4" -I"$MUSL/src/internal" "$src" -o "$o"
        n=$((n + 1))
    fi
done
echo "musl: $n file(s) compiled"
[ -n "$ONLY_COMPILE" ] && exit 0

# 3. the game code (work/up/recomp/*.c), 4 at a time: the biggest file takes ~200 s and ~1 GB
export CC GEN
export TARGET_S="${TARGET[*]}" UPINC="$UP/runtime/include" GAMEOBJ="$GAMEOBJ_DIR"
ls "$GEN"/recomp/*.c | xargs -P 4 -I{} bash -c '
    src="{}"; o="$GAMEOBJ/$(basename "$src" .c).o"
    if [ ! -f "$o" ] || [ "$src" -nt "$o" ]; then
        "$CC" $TARGET_S -c -fPIC -std=c11 -O2 -ffp-contract=off -D_GNU_SOURCE -Wall -Wno-unused-label \
            -I"$UPINC" -I"$GEN/recomp" "$src" -o "$o" || { echo "FAILED $src" >&2; exit 255; }
    fi'
echo "game code: $(ls "$GAMEOBJ_DIR"/*.o | wc -l) object(s)"

# 4. link libmain.so: the runtime, musl, the game code. SDL loads it and calls SDL_main (android_main.c).
GAME_OBJS=$(ls "$GAMEOBJ_DIR"/*.o | wc -l)
[ "$GAME_OBJS" -gt 0 ] || { echo "no game objects in work/build/obj-game" >&2; exit 1; }
RSP="$OUT/link.rsp"
{ ls "$OBJ"/*.o "$OBJ"/musl/*.o "$GAMEOBJ_DIR"/*.o | sed 's/.*/"&"/'; } > "$RSP"
"$CC" "${TARGET[@]}" -shared -o "$OUT/lib/$ABI/libmain.so" @"$RSP" \
    -L"$SDL/lib/$ABI" -lSDL3 -llog -landroid -lm -ldl -Wl,--no-undefined -Wl,-z,max-page-size=16384
cp "$SDL/lib/$ABI/libSDL3.so" "$OUT/lib/$ABI/"
cp "$T/../sysroot/usr/lib/$LIBCXX/libc++_shared.so" "$OUT/lib/$ABI/" 2>/dev/null || true
echo "linked libmain.so ($(du -h "$OUT/lib/$ABI/libmain.so" | cut -f1)) from $GAME_OBJS game objects"

# 5. Java: SDL's glue (org.libsdl.app, unchanged) and ours (the activity, the touch controls)
find "$SDL/java" "$HERE/java" -name '*.java' | sed 's/.*/"&"/' > "$OUT/java.list"  # SDL's glue + ours
"$JAVA_HOME/bin/javac.exe" -encoding UTF-8 -nowarn -source 11 -target 11 -classpath "$JAR" -d "$OUT/classes" @"$OUT/java.list"
(cd "$OUT/classes" && "$B/d8.bat" --min-api 29 --lib "$JAR" --output "$OUT/dex" $(find . -name '*.class'))

# 6. APK
"$B/aapt2.exe" link --manifest "$HERE/AndroidManifest.xml" -I "$JAR" -o "$OUT/base.apk"
(cd "$OUT" && python -c "
import zipfile, os
z = zipfile.ZipFile('base.apk', 'a', zipfile.ZIP_DEFLATED)
for f in sorted(os.listdir('lib/$ABI')):
    z.write('lib/$ABI/' + f)
z.write('dex/classes.dex', 'classes.dex')
z.close()")
"$B/zipalign.exe" -f 4 "$OUT/base.apk" "$OUT/aligned.apk"
"$B/apksigner.bat" sign --ks "$USERPROFILE/.android/debug.keystore" --ks-pass pass:android \
    --ks-key-alias androiddebugkey --out "$OUT/yw4recomp$SUF.apk" "$OUT/aligned.apk" 2>/dev/null
ls -la "$OUT/yw4recomp$SUF.apk"
