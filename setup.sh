#!/bin/bash
set -euo pipefail
echo "=========================================="
echo " ⚡ QuantCore V1.2.1 Initialization"
echo "=========================================="

OS_NAME="$(uname -s)"
echo "[1/5] Installing system dependencies ($OS_NAME)..."
if [ "$OS_NAME" = "Darwin" ]; then
    if command -v brew >/dev/null 2>&1; then
        brew install cmake openssl zlib || true
    else
        echo "WARN: Homebrew not found. Install cmake, OpenSSL and zlib manually."
    fi
elif command -v apt-get >/dev/null 2>&1; then
    if command -v sudo >/dev/null 2>&1; then SUDO="sudo"; else SUDO=""; fi
    $SUDO apt-get update
    $SUDO apt-get install -y build-essential cmake python3-dev libssl-dev zlib1g-dev python3-venv
else
    echo "WARN: unsupported package manager. Install cmake, a C++20 compiler, OpenSSL and zlib manually."
fi

echo "[2/5] Setting up Python Virtual Environment..."
python3 -m venv .venv
source .venv/bin/activate
pip install -U -r requirements.txt
pip install pybind11

# Offline / reproducible builds: point CMake at local dependency checkouts.
#   export FETCHCONTENT_SOURCE_DIR_PYBIND11=/path/to/pybind11
#   export FETCHCONTENT_SOURCE_DIR_DUCKDB=/path/to/duckdb
#   export FETCHCONTENT_SOURCE_DIR_SPDLOG=/path/to/spdlog
#   export FETCHCONTENT_SOURCE_DIR_JSON=/path/to/json
# CMake then uses those folders instead of cloning from GitHub.
if [ -n "${FETCHCONTENT_SOURCE_DIR_DUCKDB:-}" ]; then
    echo "INFO: using local dependency source for DuckDB: $FETCHCONTENT_SOURCE_DIR_DUCKDB"
fi

JOB_COUNT="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)"

echo "[3/5] Compiling C++ Analytics Engine..."
# Keep the existing build tree when present so rebuilds are incremental.
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$JOB_COUNT"
cp build/quantcore_cpp*.so python/quantcore/
# libduckdb must sit next to the extension so $ORIGIN RPATH resolves it.
if [ -f build/_deps/duckdb-build/src/libduckdb.so ]; then
    cp build/_deps/duckdb-build/src/libduckdb.so python/quantcore/
elif [ -f build/_deps/duckdb-build/src/libduckdb.dylib ]; then
    cp build/_deps/duckdb-build/src/libduckdb.dylib python/quantcore/
fi

echo "[4/5] Compiling Nexus Simulated Microstructure Engine..."
cmake -S nexus -B nexus/build -DCMAKE_BUILD_TYPE=Release
cmake --build nexus/build -j"$JOB_COUNT"

echo "[5/5] Seeding Starter Universe..."
python3 python/scripts/seed_universe.py

echo ""
echo "=========================================="
echo " 🔎 Verifying build (fail loudly, not silently)"
echo "=========================================="
missing=0
ls python/quantcore/quantcore_cpp*.so >/dev/null 2>&1 || ls python/quantcore/quantcore_cpp*.dylib >/dev/null 2>&1 || { echo "MISSING: python/quantcore/quantcore_cpp*.so — C++ analytics build failed"; missing=1; }
[ -f python/quantcore/libduckdb.so ] || [ -f python/quantcore/libduckdb.dylib ] || { echo "MISSING: python/quantcore/libduckdb.* — DuckDB library was not copied next to the extension"; missing=1; }
[ -x nexus/build/nexus_core ] || { echo "MISSING: nexus/build/nexus_core — Nexus engine build failed"; missing=1; }
[ "$missing" -eq 0 ] || { echo "SETUP INCOMPLETE — fix the items above before running the TUI."; exit 1; }

python3 - <<'PY'
import sys
sys.path.insert(0, "python")
from quantcore import quantcore_cpp
print(f"[OK] quantcore_cpp {quantcore_cpp.version()} imported")
PY

echo ""
echo "=========================================="
echo " ✅ SETUP COMPLETE"
echo "=========================================="
echo " Activate venv: source .venv/bin/activate"
echo " Run TUI: python3 infra_tui.py"
echo " Optional — unit tests:"
echo "   pytest"
echo "   cmake -S cpp/tests -B build-cpptests && cmake --build build-cpptests"
echo "   ctest --test-dir build-cpptests --output-on-failure"
