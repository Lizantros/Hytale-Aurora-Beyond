#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
mkdir "$stage/pack"
"${CC:-cc}" -std=gnu11 -O2 "$root/tools/linux_test/horizons.c" -o "$stage/test" -lEGL -lpthread -lm
cd "$root/shaderpack"
EGL_PLATFORM=surfaceless "$stage/test" "$stage/pack"
