# Aurora Horizons for Linux

Horizons draws simplified terrain that the game has previously submitted. It supplements Hytale's own terrain. It does not generate unseen chunks, replace the simulation or change the game's view distance. The feature is experimental and off by default.

## First run

Close Hytale. From this repository, with the NVIDIA driver active and OpenGL development headers installed, run:

```bash
AU_DLSS=1 ./install.sh --optimized --horizons
```

This requires a successful DLSS probe, keeps the existing Frame Generation multiplier and Super Resolution setting, and enables sparse lights, adaptive sampling, distance shading and a cache for each world. For a non-NVIDIA installation, omit the environment assignment. The Linux build needs GL/glcorearb.h for Horizons. The renderer checks for OpenGL 4.5 or the equivalent features exposed as extensions on Hytale's 4.1 context.

1. Open **Home → General**. Horizons follows the view distance set in Hytale's own menu, which **Native terrain radius** only replaces if the game does not report it. **Horizon distance** starts at 2,048. The other choices are 1,024 and 4,096.
2. In an outdoor area, look across a hillside, move away until it leaves the native view radius, then turn back. A fresh cache starts empty. Travel and face the land you want to retain.
3. Check the active shaderpack's hook.log for `horizons: GPU terrain pipeline ready` and a line with the world's folder. Missing extensions and shader link failures are logged. If a driver rejects a shader or the horizon looks wrong, set **Horizons cache** to **Off**. To disable it outside the game, set AU_HORIZONS to 0 in the installed include/AU_Settings.glsl.
4. To assess throughput, first keep native distance unchanged and compare the feature off and on. Then try 192 in Hytale. The second comparison trades native detail and simulation range for a cheaper foreground. Measure rendered FPS with frame generation disabled. See [the benchmark procedure](rendering-benchmarks.md).

**Each world has its own cache.** With **Horizons cache** on **Automatic**, terrain is kept in one folder for each world under Client/.aurora/horizons. The hook reads where you are from the log that Hytale writes while it runs, and neither records nor draws anything between two worlds.

- Single player: the folder follows the save, the dimension and the identifier in the world's settings. A world deleted and made again under the same name starts empty.
- Servers: the folder follows the address. Servers do not tell the client which dimension it is in, so each arrival begins a new folder and compares the shape of its chunks with the folders already kept for that address. A few hilly chunks seen before are enough to recognise one, usually at once. If you arrive in a part you have never seen, the terrain is kept apart from the rest of that dimension.
- Instances made anew for each visit are recognised the same way.
- A friend's world, or a server that sends you to a changing address, looks like a new server each time.

**Session** forgets the terrain when you leave a world. It is also what happens if the log cannot be read. To forget one world, close the game and delete its folder. Changes are saved after about 20 seconds, so the most recent observations can be lost on exit. The former slots (horizons-2 to horizons-5) are no longer read and can be deleted.

## Checking the cache

Press **Ctrl+F9** in the world to cover the window with three pictures: the frame the game shows, the same view drawn from the Horizons cache alone at every distance, and a map of the cache seen from above. On the map the white circle is the native terrain radius, the orange one the Horizon distance and the arrow the camera. Checkered areas have not been seen yet. The MAP label turns orange while terrain is being converted or read from disk. The cache has no lighting or entities, so compare shapes and colors only. Press Ctrl+F9 again to close. Horizons cache must not be Off.

## With the shaderpack off

Horizons also works when Aurora's shaders are turned off, which is the cheapest way to play. The hook then adds a few lines to five of the game's own shaders (DeferredFS, MapChunkVS, SkyFS, CloudsFS and BasicFS): the distant terrain gets Hytale's own light and fog, the sky stays behind it, and the fog moves out to the end of the known terrain. If a game update changes these shaders so that the lines no longer fit, they are left as they are and Horizons is not shown in this mode. See `build_vanilla` in hook/hook.c and shaderpack/horizons/vanilla.glsl.

## How it works

- When the game draws a chunk mesh it has not recorded yet, or one whose size changed, the hook copies its vertices and indices on the GPU into a mapped buffer, a few meshes per frame, without waiting. Every mesh is read again after 1,800 to 2,300 frames to catch other edits. The block textures are read once, a page at a time, and checked again three times later.
- A low priority worker thread turns each mesh into small colored surfaces of 8 bytes: one per visible block face, with its color, light and a hint of its texture, and tufts for leaves and plants. Eight chunks are grouped into one of the next level, six times over, so the coarsest covers 1,024 blocks. Cliffs, overhangs, water and tree shapes are therefore kept.
- The worker saves the terrain in files of 8 x 8 columns for each level and loads those around the camera, coarse levels first.
- The level follows the distance so that a block covers about three pixels where blocks give way to groups of eight. Nodes outside the view and faces that point away are skipped, and one multi-draw call draws the rest into its own color and depth target. Nothing is drawn where the scene already covers the sky.
- Horizons draws every known chunk that Hytale has not drawn in the current frame, whatever the reason. There is no assumed radius, so there is no gap between the two when the game draws a smaller area, for example from high up.
- The distant pixels get the lighting and fog of native terrain. Hytale draws the sky, the sun and the clouds after the lighting, and those shaders leave the distant pixels alone. The fog that hides the edge of the world starts at the view distance only where nothing further is known. In 32 directions the hook finds how far the terrain is known without a wide gap, and the fog moves out to there.
- Temporal AA and the DLSS/Frame Generation motion path use the distance of the distant surfaces instead of treating those pixels as infinitely far. Native depth values are never replaced.
- Distance shading independently reduces sample budgets for distant GTAO, soft shadows, shafts, reflections and screen-space GI. The first 64 blocks retain the existing budgets. This option and Horizons are independent of the sparse-light and adaptive-sampling switches.

Limits: entities and block entities are not recorded, distant terrain casts no shadows, and terrain that was never on screen stays unknown.

In a synthetic test world of 169 copies of a recorded area on an NVIDIA GPU at 1478 x 832, the distant terrain took 0.1 to 0.3 ms of GPU time and about 0.1 ms of CPU time per frame, and used 152 MB on disk. The surface pool takes 96 MB of video memory and the transfer buffers 24 MB of system memory, plus two targets of the render size.

## Development checks

Run after shader preparation with glslangValidator and EGL development files installed:

```bash
python3 tools/check_render_variants.py
MESA_GL_VERSION_OVERRIDE=4.1 MESA_GLSL_VERSION_OVERRIDE=410 bash tools/linux_test/horizons.sh
bash tools/dlss_test/test_linux.sh
python3 tools/linux_test/check_scatter.py
python3 -m unittest discover -s tools/linux_test
```

The headless test draws synthetic chunk meshes laid out like Hytale's. It verifies recording, colors, the border with native chunks also from high up, hidden regions, terrain edits, the files, the Ctrl+F9 view, graphics state, separate worlds and the recognition of dimensions. test_horizon_place.py follows logs like Hytale's. Exit 77 means a suitable EGL context was unavailable. Mesa overrides are for this test only.
