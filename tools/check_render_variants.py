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


def check():
    for name in ('DeferredFS', 'DeferredShadowFS'):
        source = include((PACK / 'programs' / (name + '.glsl')).read_text())
        for lights, fast, linear, family, taa in itertools.product((0, 1), (0, 1), (0, 1), range(4), (0, 1)):
            flags = dict(USE_LINEAR_Z=linear, USE_SSAO=1, USE_NORMAL_BIAS=linear,
                         USE_CLEAN_BACKFACES=linear, USE_DEFERRED_SHADOW=1,
                         USE_DEFERRED_SHADOW_BLURRED=1, INPUT_NORMALS_IN_WS=1, USE_FOG=1)
            code = source.replace('#version 410 core', '#version 410 core\n' +
                                  ''.join(f'#define {k} {v}\n' for k, v in flags.items()), 1)
            options = dict(FAST_LIGHTS=lights, TAA=taa, FAST_SAMPLING=fast, PRESET=1 if family < 2 else 2,
                           LOCAL_LIGHTS=int(family != 0), SSS_VOXEL=int(family != 0),
                           PATH_TRACING=int(family == 3), PCSS=int(family >= 2))
            for key, value in options.items():
                code = re.sub(rf'^#define AU_{key} \d+', f'#define AU_{key} {value}', code, flags=re.M)
            result = subprocess.run(['glslangValidator', '--stdin', '-S', 'frag'], input=code, text=True)
            if result.returncode:
                raise RuntimeError((name, flags, options))
    print('128 fragment variants passed')


if __name__ == '__main__':
    check()
