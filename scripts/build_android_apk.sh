#!/usr/bin/env bash
set -euo pipefail

# End-to-end Android ARM64 APK build script for NFSU2 Android Evolved.
# Usage:
#   bash scripts/build_android_apk.sh /path/to/SPEED2.EXE [/path/to/server.dll]
# Or if src/recomp/gen/recomp_*.c has already been generated locally:
#   bash scripts/build_android_apk.sh

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

SPEED2_EXE="${1:-}"
SERVER_DLL="${2:-}"
PCRECOMP_DIR="${PCRECOMP:-$(cd "$ROOT/.." && pwd)/pcrecomp}"
DXVK_REF_DIR="$(cd "$ROOT/.." && pwd)/dxvk-native"
export ANDROID_HOME="${ANDROID_HOME:-/opt/android-sdk}"
export ANDROID_SDK_ROOT="$ANDROID_HOME"

PYTHON="${PYTHON:-python3}"
if ! "$PYTHON" -c "import capstone, pefile; assert int(capstone.__version__.split('.')[0]) >= 5" >/dev/null 2>&1 \
   && [ -x /usr/bin/python3 ] \
   && /usr/bin/python3 -c "import capstone, pefile; assert int(capstone.__version__.split('.')[0]) >= 5" >/dev/null 2>&1; then
    PYTHON="/usr/bin/python3"
fi

echo "==> [1/5] Checking git submodules (libadrenotools)..."
if [ ! -f "$ROOT/third_party/libadrenotools/CMakeLists.txt" ]; then
    git submodule update --init --recursive
fi

echo "==> [2/5] Preparing patched pcrecomp toolchain..."
if [ ! -d "$PCRECOMP_DIR/.git" ]; then
    git clone https://github.com/sp00nznet/pcrecomp.git "$PCRECOMP_DIR"
    (
        cd "$PCRECOMP_DIR"
        git checkout 35548b8
        git config user.name "builder"
        git config user.email "builder@localhost"
        git am "$ROOT"/patches/pcrecomp/*.patch
    )
fi
export PCRECOMP="$PCRECOMP_DIR"

echo "==> [3/5] Preparing DXVK Native 1.9.2b + Vulkan 1.1 shaders..."
EXPECTED_PREPARE_SHA256="$(sha256sum "$ROOT/ports/dxvk_android/prepare.py" | awk '{print $1}')"
ACTUAL_PREPARE_SHA256="$(tr -d '[:space:]' < "$ROOT/build/dxvk-source/ANDROID_PREPARE_SHA256" 2>/dev/null || true)"
if [ "$ACTUAL_PREPARE_SHA256" != "$EXPECTED_PREPARE_SHA256" ]; then
    if [ ! -d "$DXVK_REF_DIR/.git" ]; then
        git clone --branch native-1.9.2b --depth 1 https://github.com/Joshua-Ashton/dxvk-native.git "$DXVK_REF_DIR"
    fi
    "$PYTHON" "$ROOT/ports/dxvk_android/prepare.py" "$DXVK_REF_DIR" "$ROOT/build/dxvk-source"
fi
if [ ! -d "$ROOT/build/dxvk-source/generated" ] || [ -z "$(ls -A "$ROOT/build/dxvk-source/generated" 2>/dev/null || true)" ]; then
    "$PYTHON" "$ROOT/ports/dxvk_android/shaders.py" "$ROOT/build/dxvk-source"
fi

echo "==> [4/5] Checking lifted C sources (src/recomp/gen)..."
if [ -n "$SPEED2_EXE" ]; then
    if [ ! -f "$SPEED2_EXE" ]; then
        echo "ERROR: SPEED2.EXE not found at: $SPEED2_EXE" >&2
        exit 1
    fi
    EXE_SHA1="$(sha1sum "$SPEED2_EXE" | awk '{print $1}')"
    echo "    SPEED2.EXE SHA-1: $EXE_SHA1"
    if [[ "$EXE_SHA1" == f4bb0d99* ]]; then
        export NFSU2_EXE_BUILD="f4bb0d99"
        echo "    Detected R36S / f4bb0d99 SPEED2.EXE build -> NFSU2_EXE_BUILD=f4bb0d99"
    fi
    mkdir -p "$ROOT/work" "$ROOT/src/recomp/gen"
    if ! ls "$ROOT/src/recomp/gen"/recomp_*.c >/dev/null 2>&1; then
        if [ ! -s "$ROOT/work/SPEED2.analysis.exe" ]; then
            "$PYTHON" "$ROOT/scripts/normalize_exe.py" "$SPEED2_EXE" "$ROOT/work/SPEED2.analysis.exe"
        fi
        if [ ! -s "$ROOT/work/seeds_all.json" ]; then
            "$PYTHON" "$PCRECOMP_DIR/tools/cpp/vtable_scan.py" "$ROOT/work/SPEED2.analysis.exe" --seeds "$ROOT/work/vtable_seeds.json"
            "$PYTHON" "$PCRECOMP_DIR/tools/cpp/rtti.py" "$ROOT/work/SPEED2.analysis.exe" --seeds "$ROOT/work/rtti_seeds.json"
            "$PYTHON" -c "import json; json.dump(json.load(open('$ROOT/work/vtable_seeds.json')) + json.load(open('$ROOT/work/rtti_seeds.json')), open('$ROOT/work/seeds_all.json', 'w'))"
        fi
        if [ ! -s "$ROOT/work/catalog.json" ]; then
            "$PYTHON" "$ROOT/scripts/run_lift.py" catalog "$ROOT/work/SPEED2.analysis.exe" "$ROOT/work/seeds_all.json" "$ROOT/work/catalog.json.tmp"
            mv -f "$ROOT/work/catalog.json.tmp" "$ROOT/work/catalog.json"
        fi
        "$PYTHON" "$ROOT/scripts/run_lift.py" lift "$ROOT/work/SPEED2.analysis.exe" "$ROOT/work/catalog.json" "$ROOT/src/recomp/gen"
    fi
fi

if [ -n "$SERVER_DLL" ] && [ -f "$SERVER_DLL" ]; then
    mkdir -p "$ROOT/work" "$ROOT/src/recomp/gen_server"
    if ! ls "$ROOT/src/recomp/gen_server"/server_recomp_*.c >/dev/null 2>&1; then
        "$PYTHON" "$ROOT/scripts/prepare_module.py" "$SERVER_DLL" 0x00A00000 "$ROOT/work/server.analysis.dll" "$ROOT/work/server_seeds.json"
        "$PYTHON" "$ROOT/scripts/run_lift.py" catalog "$ROOT/work/server.analysis.dll" "$ROOT/work/server_seeds.json" "$ROOT/work/server_catalog.json"
        "$PYTHON" "$ROOT/scripts/run_lift.py" lift "$ROOT/work/server.analysis.dll" "$ROOT/work/server_catalog.json" "$ROOT/src/recomp/gen_server" --prefix server_
    fi
fi

if ! ls "$ROOT/src/recomp/gen"/recomp_*.c >/dev/null 2>&1; then
    echo "ERROR: Missing lifted game sources in src/recomp/gen/recomp_*.c." >&2
    echo "Pass your SPEED2.EXE path to generate them: bash scripts/build_android_apk.sh /path/to/SPEED2.EXE" >&2
    exit 2
fi

echo "==> [5/5] Building Android ARM64 APK..."
cd "$ROOT/android"
chmod +x ./gradlew
./gradlew --no-daemon assembleDebug

APK_OUT="$ROOT/android/app/build/outputs/apk/debug/app-debug.apk"
FINAL_APK="$ROOT/NFSU2-AndroidEvolved-custom-arm64.apk"
cp -f "$APK_OUT" "$FINAL_APK"
echo "==> APK ready: $FINAL_APK ($(du -h "$FINAL_APK" | awk '{print $1}'))"
