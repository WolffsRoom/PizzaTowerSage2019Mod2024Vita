#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -f packaging/assets/pt19plus_patch.pak || { echo "Run scripts/prepare-packaging.py first."; exit 1; }
: "${VITASDK:?VITASDK must be set}"
jobs="${JOBS:-$(nproc)}"
make -C third_party/vitaGL -j"$jobs" SOFTFP_ABI=1 NO_SPLASHSCREEN=1 NO_DEBUG=1
cmake -S src -B build -DCMAKE_BUILD_TYPE=Release -DPORT_VERSION="${PORT_VERSION:-01.01}" -DPORT_BUILD_LABEL="${PORT_BUILD_LABEL:-source}"
cmake --build build --parallel "$jobs"
echo "VPK: build/PizzaTower19Plus.vpk"
