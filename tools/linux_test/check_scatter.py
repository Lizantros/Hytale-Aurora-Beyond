"""Run the actual GLSL scatter and gather paths with deterministic cache weights."""
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
voxel = (HERE.parents[1] / 'shaderpack/include/AU_Voxel.glsl').read_text()
emitter = voxel.split('vec3 AU_EmitterPosition(', 1)[1].split('}', 1)[0]
builders = voxel[voxel.index('void AU_BuildLocalLightTileWord'):voxel.index('#ifndef AU_LOCAL_LIGHT_BUDGET')]
source = """#version 430 core
#define AU_FAST_LIGHTS 1
#define AU_PT_MAX_LIGHTS 1024u
#define AU_VOX_SIZE ivec3(256,128,256)
#define AU_LOCAL_LIGHT_RANGE radiusSetting
#define AU_LOCAL_LIGHT_SOFTNESS 0.0
uniform float radiusSetting;
const int uHookLocalLightTiles = 2;
layout(r32ui, binding=0) uniform uimage2D auLights;
float pow2(float v) { return v*v; }
float AU_CachedLightWeight(uint slot, uint cell) { return slot % 13u == 5u ? 0.0 : 1.0; }
vec3 AU_EmitterPosition(""" + emitter + '}\n' + builders + """
void main() { AU_BuildLocalLightTile(97); discard; }
"""
with tempfile.TemporaryDirectory() as temp:
    binary = Path(temp) / 'scatter'
    subprocess.run([os.getenv('CC', 'cc'), HERE / 'scatter.c', '-lEGL', '-lGL', '-o', binary], check=True)
    result = subprocess.run([binary], input=source, text=True,
                            env={'EGL_PLATFORM': 'surfaceless', **os.environ})
    if result.returncode == 77:
        print('SKIP: EGL OpenGL 4.3 unavailable')
    raise SystemExit(result.returncode)
