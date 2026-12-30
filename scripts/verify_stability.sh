#!/usr/bin/env bash
# QuantCore stability gate: clean C build, C tests, whitespace check.
set -euo pipefail
cd "$(dirname "$0")/.."

make clean
make
make test
git diff --check
