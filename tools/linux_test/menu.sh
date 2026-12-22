#!/usr/bin/env bash
# Menu test. Optional argument: a folder for PNG previews.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
mkdir -p "$stage/pack/include" "$stage/pack/presets"
cp "$root/shaderpack/options.txt" "$stage/pack/"
cp -r "$root/shaderpack/fonts" "$stage/pack/"
cp "$root/shaderpack/include/AU_Settings.glsl" "$stage/pack/include/"
cp "$root/shaderpack/presets/"{default,old-default}.glsl "$stage/pack/presets/"
flags=(-DAU_HAS_DLSS=0)
sdk=${DLSS_SDK_DIR:-"$root/third_party/DLSS"}
vulkan=${VULKAN_HEADERS_DIR:-"$root/third_party/vulkan"}
if [[ -f "$sdk/include/nvsdk_ngx_defs_dlssg.h" && -f "$vulkan/include/vulkan/vulkan.h" ]]; then
    flags=(-DAU_HAS_DLSS=1 -DAU_HAS_FRAMEGEN=1 "-I$sdk/include" "-I$vulkan/include" "$root/hook/aud_dlss.c" "$root/hook/aud_framegen_linux.c")
fi
if printf '#include <GL/glcorearb.h>\n' | "${CC:-cc}" -E -x c - >/dev/null 2>&1; then
    flags+=(-DAU_HAS_HORIZONS=1 "$root/hook/horizons.c" "$root/hook/horizon_world.c" "$root/hook/horizon_voxels.c" "$root/hook/horizon_place.c")
fi
"${CC:-cc}" -std=gnu11 -O1 -g ${SANITIZE:-} $(pkg-config --cflags cairo) "$root/tools/linux_test/menu.c" "${flags[@]}" \
    -o "$stage/menu" $(pkg-config --libs cairo) -lEGL -ldl -lpthread -lm
EGL_PLATFORM=surfaceless "$stage/menu" "$stage/pack" "$@"
