"""Horizons with the shaderpack off: the hook's edits of the game's own shaders must compile."""
import itertools
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from check_render_variants import PACK

STAGES = {'DeferredFS': 'frag', 'SkyFS': 'frag', 'CloudsFS': 'frag', 'BasicFS': 'frag', 'MapChunkVS': 'vert'}


def original(name):
    """The game's shader alone, never the pack's version of an include."""
    text = (PACK / 'original' / name).read_text()
    return re.sub(r'^\s*#include "([^"]+)"', lambda m: original(m[1]), text, flags=re.M)


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('cc'), 'needs glslangValidator and cc')
class VanillaHorizons(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        hook = (ROOT / 'hook/hook.c').read_text()
        strings = hook[hook.index('// Growable string'):hook.index('// Real GL entry points')]
        start = hook.index('static int horizonSlot;')
        build = hook[start:hook.index('#endif', start)]
        source = Path(cls.folder.name, 'patch.c')
        source.write_text('#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n' + strings + '''
static char *slurp(FILE *f) { char *b = calloc(1, 1 << 20); fread(b, 1, (1 << 20) - 1, f); return b; }
static char *read_file(const char *name, size_t *size)
{ (void)name; (void)size; FILE *f = fopen("horizons/vanilla.glsl", "rb"); char *b = slurp(f); fclose(f); return b; }
''' + build + '''
int main(int c, char **v)
{ (void)c; horizonSlot = atoi(v[2]); char *out = build_vanilla(slurp(stdin), v[1]); if (!out) return 3; fputs(out, stdout); return 0; }
''')
        cls.tool = str(Path(cls.folder.name, 'patch'))
        subprocess.run(['cc', '-std=gnu11', '-w', source, '-o', cls.tool], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()

    def patch(self, name, text, slot=2):
        return subprocess.run([self.tool, name, str(slot)], input=text, text=True, capture_output=True, cwd=PACK)

    def compile(self, name, text):
        return subprocess.run(['glslangValidator', '--stdin', '-S', STAGES[name]], input=text, text=True, capture_output=True)

    def variants(self, name):
        base = original(name + '.glsl')
        common = dict(USE_FOG=1, EFFECT_WIND=1, EFFECT_RIPPLE=2, EFFECT_ICE=3, EFFECT_WATER=4, EFFECT_WATERENVIRONMENTCOLOR=5,
                      EFFECT_WATERENVIRONMENTTRANSITION=6, EFFECT_SLIME=7, EFFECT_LAVA=8, SHADING_FLAT=1,
                      SHADING_FULLBRIGHT=2, SHADING_REFLECTIVE=3, MAX_NODES_COUNT=256)
        names = {'DeferredFS': ('USE_SKY_AMBIENT', 'USE_MOOD_FOG', 'USE_LINEAR_Z', 'USE_SSAO', 'USE_CLOUDS_SHADOWS'),
                 'MapChunkVS': ('ALPHA_BLEND', 'USE_MOOD_FOG', 'NEAR', 'USE_FOG', 'USE_SCENE_DATA_OVERRIDE'),
                 'BasicFS': ('WRITE_ALPHA', 'USE_DISCARD')}.get(name, ('USE_MOOD_FOG',))
        for values in itertools.product((0, 1), repeat=len(names)):
            flags = {**common, **dict(zip(names, values))}
            if name == 'MapChunkVS':
                flags.update(DEFERRED=1 - flags['ALPHA_BLEND'], USE_COMPRESSED_POSITION=1)
            yield flags, base.replace('#version 410 core', '#version 410 core\n' + ''.join(
                f'#define {k} {v}\n' for k, v in flags.items()), 1)

    def test_every_variant_compiles(self):
        for name in STAGES:
            compiled = previews = 0
            for flags, text in self.variants(name):
                if self.compile(name, text).returncode:
                    continue  # not a combination of the game's
                patched = self.patch(name, text)
                self.assertEqual(patched.returncode, 0, name)
                result = self.compile(name, patched.stdout)
                self.assertEqual(result.returncode, 0, (name, flags, result.stdout))
                compiled += 1
                previews += flags.get('USE_SCENE_DATA_OVERRIDE', 0)
            self.assertGreater(compiled, 0, name)
            if name == 'MapChunkVS':
                self.assertGreater(previews, 0)  # the blocks shown in menus

    def test_untouched_without_horizons(self):
        text = original('DeferredFS.glsl')
        self.assertEqual(self.patch('DeferredFS', text, 0).returncode, 3)
        self.assertEqual(self.patch('ParticleFS', text).returncode, 3)


if __name__ == '__main__':
    unittest.main()
