"""Compile representative fragment variants after shader preparation."""
import itertools
import re
import subprocess
from pathlib import Path

PACK = Path(__file__).resolve().parents[1] / 'shaderpack'


def expand(name):
    path = next(p / name for p in [PACK / 'include', PACK / 'original'] if (p / name).exists())
    return include(path.read_text())


def include(text):
    return re.sub(r'^\s*#include "([^"]+)"', lambda m: expand(m[1]), text, flags=re.M)


def check_terrain():
    from prepare_shaders import make_map_chunk_vs
    source = include(make_map_chunk_vs((PACK / 'original/MapChunkVS.glsl').read_text()))
    flags = dict(USE_FOG=1, USE_LINEAR_Z=1, NEAR=1, USE_COMPRESSED_POSITION=1,
                 EFFECT_WIND=1, EFFECT_RIPPLE=2, EFFECT_ICE=3, EFFECT_WATER=4,
                 EFFECT_WATERENVIRONMENTCOLOR=5, EFFECT_WATERENVIRONMENTTRANSITION=6,
                 EFFECT_SLIME=7, EFFECT_LAVA=8, SHADING_FLAT=1, SHADING_FULLBRIGHT=2,
                 SHADING_REFLECTIVE=3, MAX_NODES_COUNT=256)
    for local, (alpha, blend, animated) in itertools.product((0, 1), ((0,0,0), (1,0,0), (0,1,0), (0,0,1))):
        flags.update(DEFERRED=1-blend, ALPHA_TEST=alpha, ALPHA_BLEND=blend, ANIMATED=animated)
        code = source.replace('#version 410 core', '#version 410 core\n' +
                              ''.join(f'#define {key} {value}\n' for key, value in flags.items()), 1)
        for key, value in dict(HORIZONS=2, LOCAL_LIGHTS=local, SSS_VOXEL=local, FAST_LIGHTS=1).items():
            code = re.sub(rf'^#define AU_{key} \d+', f'#define AU_{key} {value}', code, flags=re.M)
        subprocess.run(['glslangValidator', '--stdin', '-S', 'vert'], input=code, text=True, check=True)
    for path in sorted(p for p in (PACK / 'horizons').iterdir() if p.suffix != '.glsl'):
        subprocess.run(['glslangValidator', path], check=True)
    print('8 chunk vertex variants and the terrain pipeline shaders passed')


def check():
    check_terrain()
    for name in ('DeferredFS', 'DeferredShadowFS'):
        source = include((PACK / 'programs' / (name + '.glsl')).read_text())
        for lights, fast, linear, family, taa in itertools.product((0, 1), (0, 1), (0, 1), range(4), (0, 1)):
            flags = dict(USE_LINEAR_Z=linear, USE_SSAO=1, USE_NORMAL_BIAS=linear,
                         USE_CLEAN_BACKFACES=linear, USE_DEFERRED_SHADOW=1,
                         USE_DEFERRED_SHADOW_BLURRED=1, INPUT_NORMALS_IN_WS=1, USE_FOG=1)
            code = source.replace('#version 410 core', '#version 410 core\n' +
                                  ''.join(f'#define {k} {v}\n' for k, v in flags.items()), 1)
            options = dict(HORIZONS=fast, DISTANCE_SHADING=lights, FAST_LIGHTS=lights, TAA=taa, FAST_SAMPLING=fast, PRESET=1 if family < 2 else 2,
                           LOCAL_LIGHTS=int(family != 0), SSS_VOXEL=int(family != 0),
                           PATH_TRACING=int(family == 3), PCSS=int(family >= 2))
            for key, value in options.items():
                code = re.sub(rf'^#define AU_{key} \d+', f'#define AU_{key} {value}', code, flags=re.M)
            result = subprocess.run(['glslangValidator', '--stdin', '-S', 'frag'], input=code, text=True)
            if result.returncode:
                raise RuntimeError((name, flags, options))
    # Frame Generation captures depth and motion in PostEffectFS, even when
    # Aurora TAA handles the native-resolution image without Super Resolution.
    for name in ('TemporalAAFS', 'PostEffectFS'):
        source = include((PACK / 'programs' / (name + '.glsl')).read_text())
        for dlss, framegen in itertools.product((0, 1), (1, 2, 3, 5)):
            code = source.replace('#version 410 core', '#version 410 core\n#define USE_LINEAR_Z 1', 1)
            for key, value in dict(HORIZONS=1, DISTANCE_SHADING=1, FAST_LIGHTS=1, FAST_SAMPLING=1, TAA=1,
                                   DLSS=dlss, DLSS_FRAMEGEN=framegen).items():
                code = re.sub(rf'^#define AU_{key} \d+', f'#define AU_{key} {value}', code, flags=re.M)
            result = subprocess.run(['glslangValidator', '--stdin', '-S', 'frag'],
                                    input=code, text=True, capture_output=True)
            if result.returncode:
                raise RuntimeError((name, dlss, framegen, result.stdout, result.stderr))
    print('128 deferred and 16 Frame Generation fragment variants passed')


if __name__ == '__main__':
    check()
