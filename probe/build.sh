#!/bin/sh
# Builds the probe APK (arm64-v8a + x86_64) and plain executables, without Gradle.
set -e
cd "$(dirname "$0")"
S="$LOCALAPPDATA/Android/Sdk"; T="$S/ndk/27.0.12077973/toolchains/llvm/prebuilt/windows-x86_64/bin"; B="$S/build-tools/35.0.0"
export JAVA_HOME="C:/Program Files/Android/Android Studio/jbr"
rm -rf out; mkdir -p out/lib/arm64-v8a out/lib/x86_64
for abi in "arm64-v8a aarch64" "x86_64 x86_64"; do set -- $abi
  "$T/clang.exe" --target=$2-linux-android26 -O2 -shared -fPIC probe.c gpu_probe.c vk_share.c -llog -lvulkan -lnativewindow -o out/lib/$1/libyw4probe.so
  "$T/clang.exe" --target=$2-linux-android26 -O2 -DPROBE_EXE probe.c -llog -o out/probe-$1
done
JAR="$S/platforms/android-35/android.jar"
mkdir -p out/classes out/dex
"$JAVA_HOME/bin/javac.exe" -nowarn -source 11 -target 11 -classpath "$JAR" -d out/classes java/dev/yw4recomp/probe/Main.java
"$B/d8.bat" --min-api 26 --lib "$JAR" --output out/dex $(find out/classes -name '*.class')
"$B/aapt2.exe" link --manifest AndroidManifest.xml -I "$JAR" -o out/base.apk
(cd out && python -c "import zipfile;z=zipfile.ZipFile('base.apk','a',zipfile.ZIP_DEFLATED);[z.write(p) for p in ('lib/arm64-v8a/libyw4probe.so','lib/x86_64/libyw4probe.so')];z.write('dex/classes.dex','classes.dex');z.close()")
"$B/zipalign.exe" -f 4 out/base.apk out/aligned.apk
"$B/apksigner.bat" sign --ks "$USERPROFILE/.android/debug.keystore" --ks-pass pass:android --ks-key-alias androiddebugkey --out out/yw4probe.apk out/aligned.apk
ls -la out/yw4probe.apk
