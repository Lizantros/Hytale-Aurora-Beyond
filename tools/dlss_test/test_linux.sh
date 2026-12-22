#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
sdk=${DLSS_SDK_DIR:-"$root/third_party/DLSS"}
vulkan=${VULKAN_HEADERS_DIR:-"$root/third_party/vulkan"}
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
flags=(-std=gnu11 -O1 -g -I"$sdk/include" -I"$vulkan/include" -Wno-missing-field-initializers)
"${CC:-cc}" "${flags[@]}" "$root/tools/dlss_test/linux_bridge_test.c" -o "$stage/bridge" -ldl
"$stage/bridge"
"${CC:-cc}" "${flags[@]}" $(pkg-config --cflags cairo) "$root/tools/dlss_test/linux_scale_test.c" \
    "$root/hook/aud_dlss.c" -o "$stage/scale" $(pkg-config --libs cairo) -ldl -lpthread -lm
"$stage/scale" "$root/shaderpack"
if [[ -f "$sdk/include/nvsdk_ngx_defs_dlssg.h" ]]; then
    # Profile application writes settings. Exercise it on a disposable pack.
    mkdir -p "$stage/pack/include" "$stage/pack/presets"
    cp "$root/shaderpack/options.txt" "$stage/pack/"
    cp "$root/shaderpack/include/AU_Settings.glsl" "$stage/pack/include/"
    cp "$root/shaderpack/presets/"{default,old-default}.glsl "$stage/pack/presets/"
    terrain=()
    if printf '#include <GL/glcorearb.h>\n' | "${CC:-cc}" -E -x c - >/dev/null 2>&1; then
        terrain=(-DAU_HAS_HORIZONS=1 "$root/hook/horizons.c" "$root/hook/horizon_world.c" "$root/hook/horizon_voxels.c" "$root/hook/horizon_place.c")
    fi
    "${CC:-cc}" "${flags[@]}" "${terrain[@]}" -DAU_HAS_FRAMEGEN=1 $(pkg-config --cflags cairo) \
        "$root/tools/dlss_test/linux_scale_test.c" "$root/hook/aud_dlss.c" "$root/hook/aud_framegen_linux.c" \
        -o "$stage/scale-fg" $(pkg-config --libs cairo) -ldl -lpthread -lm
    "$stage/scale-fg" "$stage/pack"
fi
"${CC:-cc}" "${flags[@]}" "$root/tools/dlss_test/linux_path_test.c" -o "$stage/path" -ldl
"$stage/path"
