# Aurora Horizons for Linux

Horizons draws simplified terrain that the game has previously submitted. It supplements Hytale's own terrain. It does not generate unseen chunks, replace the simulation or change the game's view distance. The feature is experimental and off by default.

## First run

Close Hytale. From this repository, with the NVIDIA driver active and OpenGL development headers installed, run:

```bash
AU_DLSS=1 ./install.sh --optimized --horizons
```

This requires a successful DLSS probe, keeps the existing Frame Generation multiplier and Super Resolution setting, and enables sparse lights, adaptive sampling, distance shading and a session cache. An existing persistent slot is preserved. For a non-NVIDIA installation, omit the environment assignment. The Linux build needs GL/glcorearb.h for Horizons. The renderer checks for OpenGL 4.5 or the equivalent features exposed as extensions on Hytale's 4.1 context.

1. Open **Home → General**. Horizons follows the view distance set in Hytale's own menu, which **Native terrain radius** only replaces if the game does not report it. **Horizon distance** starts at 2,048. The other choices are 1,024 and 4,096.
2. In an outdoor area, look across a hillside, move away until it leaves the native view radius, then turn back. A fresh cache starts empty. Travel and face the land you want to retain.
3. Check the active shaderpack's hook.log for `horizons: GPU terrain pipeline ready` and a slot origin. Missing extensions and shader link failures are logged. If a driver rejects a shader or the horizon looks wrong, set **Horizons cache** to **Off**. To disable it outside the game, set AU_HORIZONS to 0 in the installed include/AU_Settings.glsl.
4. To assess throughput, first keep native distance unchanged and compare the feature off and on. Then try 192 in Hytale. The second comparison trades native detail and simulation range for a cheaper foreground. Measure rendered FPS with frame generation disabled. See [the benchmark procedure](rendering-benchmarks.md).

**World isolation is manual.** Use Off before changing world, server or dimension, including in the same game process. Select a fresh Session or the matching World A–D slot only after entering the intended world. The hook has no reliable world identifier. Reusing a slot can mix terrain from different worlds. Session data is discarded on switching away or exiting. World A–D store region files in the folders horizons-2 through horizons-5 in Client/.aurora, next to the shaderpack. The session slot uses horizons-1 and is emptied when it starts. To reset a slot, close the game and remove only its folder. Saves are periodic, so the most recent observations can be lost on exit. Single-file snapshots from the first prototype (horizons-N.bin) are not read.

## Checking the cache

Press **Ctrl+F9** in the world to cover the window with three pictures: the frame the game shows, the same view drawn from the Horizons cache alone at every distance, and a map of the cache seen from above. On the map the white circle is the native terrain radius, the orange one the Horizon distance and the arrow the camera. Checkered areas have not been seen yet. The MAP label turns orange while the window moves to other regions. The cache has no lighting, water or entities, so compare shapes and colors only. Press Ctrl+F9 again to close. Horizons cache must not be Off.

## How it works

- The generated MapChunk vertex shader samples upward-facing, nonanimated opaque and cutout terrain every 30 rendered frames. It uses the chunk translation and packed block ID, samples the atlas with tint, and selects the highest block in each four-block column. No CPU vertex readback or native geometry replacement is involved.
- A compute pass merges observed columns and reduces them into a four-level height and color hierarchy. A higher observation always wins. A lower one is accepted only when the current frame shows something behind the old top, because Hytale culls hidden chunk sections and a missing top may only be out of sight.
- The hierarchy covers a window of 8 × 8 regions of 1,024 blocks. When the camera is more than 640 blocks from its center, the window moves in whole regions. A worker thread saves the regions of the old window and reads those of the new one through a fenced, persistently mapped 16 MiB buffer. New observations wait during the move, and the old window stays on screen. World slots are also saved after the first update and then at roughly 600-frame intervals. Unchanged regions are not rewritten.
- At 512, 1,024 and 2,048 blocks along either horizontal axis, the cell width doubles from four to eight, sixteen and thirty-two blocks. Each compute group merges horizontal runs of up to sixteen identical cells. Tops and walls down to the lowest neighboring column approximate the surface. Single unseen cells take the height of the lowest neighbor. Trees therefore become solid columns. Water, caves, undersides, moving objects and partially observed areas will not reconstruct faithfully. A deleted column can remain until something lower is observed with a clear view of where its top was.
- A two-level coverage mask summarizes sky depth over 16- and 64-pixel tiles. Frustum and coverage tests reject distant geometry only. Compute compacts the remaining surfaces into four GPU-generated indirect draws. Hytale still owns all native chunks and entities.
- The distant pixels get the lighting and fog of native terrain. Hytale draws the sky, the sun and the clouds after the lighting, and those shaders leave the distant pixels alone. Horizons also fills a nearer chunk until Hytale has drawn it for the first time. The fog that hides the edge of the world starts at the view distance only where nothing further is known. A compute pass finds, in 32 directions, how far the terrain is known without a gap wider than 32 blocks, and the fog moves out to there.
- A separate color and depth target supplies atmospheric shading at uncovered pixels. Temporal AA and the DLSS/Frame Generation motion path use the cached surface distance instead of treating those pixels as infinitely distant. Native depth values are never replaced. Frame pacing, seams, fog, clouds, re-projection and changes in render scale need review in gameplay.
- Distance shading independently reduces sample budgets for distant GTAO, soft shadows, shafts, reflections and screen-space GI. The first 64 blocks retain the existing budgets. This option and Horizons are independent of the sparse-light and adaptive-sampling switches.

The cache, work buffers and extra targets cost approximately 82 MiB at 1080p, plus driver overhead. Resources are retained for reuse until process exit. At an unchanged native distance, the extra terrain pass can reduce FPS. No throughput improvement is assumed.

## Development checks

Run after shader preparation with glslangValidator and EGL development files installed:

```bash
python3 tools/check_render_variants.py
MESA_GL_VERSION_OVERRIDE=4.1 MESA_GLSL_VERSION_OVERRIDE=410 bash tools/linux_test/horizons.sh
bash tools/dlss_test/test_linux.sh
python3 tools/linux_test/check_scatter.py
python3 -m unittest discover -s tools/linux_test
```

The headless test uses the actual capture include, compute programs, visibility hierarchy and indirect draw on synthetic input. It verifies color, empty and hidden regions, hidden and removed column tops, a moving window with its region files, odd viewport dimensions, graphics state and cache isolation. Exit 77 means a suitable EGL context was unavailable. Mesa overrides are for this test only.
