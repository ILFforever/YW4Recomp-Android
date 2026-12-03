#!/bin/bash
# Copies the player's game files and the shaders to a phone over USB (adb), into the app's own folder, and makes
# them readable by the app. Files adb writes belong to the shell user (2000) in folders only it and its group can
# open; the app (its own user) needs them opened up (chmod), or the runtime reports "cannot read .../main.bin".
#
#   bash app/push-data.sh [adb serial]
#
# Sources: upstream/config.local.toml's romfs_dir, and from work/up (upstream's work_dir): exefs/ (the prepared,
# decompressed modules: main.bin, sdk.bin...; NOT the raw ExeFS), build/shaders/ (ours), shaders/glsl/ (the game's,
# translated; MAIN_GLSL overrides where they come from).
set -e
export MSYS_NO_PATHCONV=1
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
command -v cygpath >/dev/null && ROOT="$(cygpath -m "$ROOT")"
ADB="$LOCALAPPDATA/Android/Sdk/platform-tools/adb"
S=(); [ -n "$1" ] && S=(-s "$1")
D=/sdcard/Android/data/dev.yw4recomp.game/files
GEN="$ROOT/work/up"
ROMFS=$(grep -E '^romfs_dir' "$ROOT/upstream/config.local.toml" | sed -E 's/.*= *"(.*)"/\1/')
GLSL="${MAIN_GLSL:-$GEN/shaders/glsl}"

"$ADB" "${S[@]}" shell "mkdir -p $D/work/build $D/work/shaders $D/save"
"$ADB" "${S[@]}" shell "rm -rf $D/exefs $D/work/build/shaders"
"$ADB" "${S[@]}" push "$GEN/exefs" "$D/exefs"
"$ADB" "${S[@]}" push "$GEN/build/shaders" "$D/work/build/shaders"
"$ADB" "${S[@]}" shell "[ -d $D/work/shaders/glsl ]" || "$ADB" "${S[@]}" push "$GLSL" "$D/work/shaders/glsl"
"$ADB" "${S[@]}" shell "[ -d $D/romfs ]" || "$ADB" "${S[@]}" push "$ROMFS" "$D/romfs"
"$ADB" "${S[@]}" shell "chmod -R a+rwX $D/exefs $D/romfs $D/work"
"$ADB" "${S[@]}" shell "ls $D; du -sh $D/romfs"
