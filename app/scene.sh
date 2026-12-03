#!/bin/bash
# One automated test run on a device or the emulator, like upstream's `python -m tools.dev.scene`:
# a fresh copy of a test save, upstream's load_save.txt replay (presses A through the title into the save, on the
# frame clock), YW4_PERF=1, then screenshots and the log/perf files pulled back.
#
#   bash app/scene.sh <save folder in upstream work/testsaves> <seconds> [KEY=VALUE ...]
#   SERIAL=emulator-5554 TAG=name bash app/scene.sh save_base_lategame 120 YW4_SHADOWS=ours
#
# The device's own save, settings.ini and env.txt are moved aside (*.keep) and restored at the end; the run plays with a
# copy of its settings.ini. Output: work/runs/<tag>/ (logcat.txt, shot_*.png, perf files). Extra KEY=VALUE go into env.txt for this run only.
set -e
export MSYS_NO_PATHCONV=1
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
command -v cygpath >/dev/null && ROOT="$(cygpath -m "$ROOT")"
ADB="$LOCALAPPDATA/Android/Sdk/platform-tools/adb"
S=(); [ -n "$SERIAL" ] && S=(-s "$SERIAL")
PKG=dev.yw4recomp.game
D=/sdcard/Android/data/$PKG/files
MAINW="${MAINW:-C:/Users/paeki/OneDrive/Desktop/Yokai Watch 4 De comp/work}"
SAVE="$1"; SECS="${2:-120}"; shift 2 || true
TAG="${TAG:-$SAVE-$(date +%H%M%S)}"
OUT="$ROOT/work/runs/$TAG"; mkdir -p "$OUT"

"$ADB" "${S[@]}" shell am force-stop $PKG
# the player's own save, settings and env.txt are set aside on the device and put back after the run
"$ADB" "${S[@]}" shell "cd $D && for f in save settings.ini env.txt; do [ -e \$f ] && [ ! -e \$f.keep ] && mv \$f \$f.keep; done;     rm -rf save settings.ini env.txt; mkdir -p work/inputs work/perf; [ -e settings.ini.keep ] && cp settings.ini.keep settings.ini; true"
"$ADB" "${S[@]}" push "$MAINW/testsaves/$SAVE" "$D/save" >/dev/null
"$ADB" "${S[@]}" push "$MAINW/inputs/${REPLAY:-load_save.txt}" "$D/work/inputs/replay.txt" >/dev/null
{ echo "YW4_REPLAY=work/inputs/replay.txt"; echo "YW4_PERF=1"; echo "YW4_RECORD=0"; for kv in "$@"; do echo "$kv"; done; } > "$OUT/env.txt"
"$ADB" "${S[@]}" push "$OUT/env.txt" "$D/env.txt" >/dev/null
"$ADB" "${S[@]}" shell "chmod -R a+rwX $D/save $D/work $D/env.txt $D/settings.ini 2>/dev/null; true"
"$ADB" "${S[@]}" logcat -c
"$ADB" "${S[@]}" shell am start -n $PKG/.YW4Activity >/dev/null 2>&1 || \
    "$ADB" "${S[@]}" shell monkey -p $PKG -c android.intent.category.LAUNCHER 1 >/dev/null
echo "run $TAG: $SECS s"
# Every 3 s: a GPU hang (a present waiting seconds stalls the whole phone) stops the run at once (STOP_ON_HANG=0
# keeps going); AFTER seconds after the replay has taken the game into the world ("replay: finished"), one
# screenshot and the run ends (nothing new is drawn in an idle scene). SECS is only the limit.
t=0; n=0; fin=-1
while [ $t -lt "$SECS" ]; do
    sleep 3; t=$((t + 3))
    # adb can fail now and then (two devices, USB): three failed reads in a row count as the phone not answering
    log=""
    for try in 1 2 3; do log=$(timeout 20 "$ADB" "${S[@]}" logcat -d -s yw4) && break; log=""; sleep 2; done
    if [ -z "$log" ]; then
        echo "HANG at ${t}s (the phone stopped answering): stopping the game"
        "$ADB" "${S[@]}" shell am force-stop $PKG || true; break
    fi
    if [ "${STOP_ON_HANG:-1}" = 1 ] && echo "$log" | grep -q -E "stall: frame [0-9]+: window present ([3-9][0-9]{2}|[0-9]{4,}).[0-9] ms"; then
        echo "HANG at ${t}s: stopping the game"; "$ADB" "${S[@]}" shell am force-stop $PKG || true; break
    fi
    [ $fin -lt 0 ] && echo "$log" | grep -q "replay: finished" && fin=$t && echo "in the world at ${t}s"
    if [ $fin -ge 0 ] && [ $t -ge $((fin + ${AFTER:-15})) ]; then
        "$ADB" "${S[@]}" shell cmd statusbar collapse >/dev/null 2>&1; sleep 1
        "$ADB" "${S[@]}" exec-out screencap -p > "$OUT/shot.png"; n=1; echo "ran ${AFTER:-15}s in the world: OK"; break
    fi
done
set +e  # from here on: keep whatever can be fetched
"$ADB" "${S[@]}" logcat -d > "$OUT/logcat.txt"
grep -E " yw4 " "$OUT/logcat.txt" | grep -E "stall|leaves out|shadowskip|perf, last|interval ms|GPU busy|game work ms" | tail -12
"$ADB" "${S[@]}" shell am force-stop $PKG
"$ADB" "${S[@]}" pull "$D/work/perf" "$OUT/perf" >/dev/null 2>&1 || true
"$ADB" "${S[@]}" shell "cd $D && rm -rf save settings.ini env.txt && for f in save settings.ini env.txt; do [ -e \$f.keep ] && mv \$f.keep \$f; done; true"
echo "done: $OUT ($n shots)"
