# Rendering benchmarks

Build the hook and install the shaderpack from the same revision. In **Home → General**, leave both switches off for the reference run. Test **Sparse light lists** and **Adaptive sampling** individually, then together. Both default to off. Turning both off restores the original shader paths.

- Sparse light lists assigns each live colored emitter to nearby 16-block cells. It uses a separate clear pass before publishing masks. At the default 8.35-block effective radius, at most 27 of 2,048 cells per emitter need a distance check. This is a geometric bound. GPU time also depends on clears, cache traffic and atomic contention.
- Adaptive sampling skips shadow filtering on masked backfaces, retains the full filter around mixed blockers and reduces work in GTAO, screen-space GI and nine-tap history filtering. With Aurora TAA and the deferred image path active, opaque shafts use half width and height. Two alternating RGBA16F slices hold the current and previous results. Reprojection rejects mismatched depth and limits brightness changes. A failed reconstruction falls back to a full ray march. Sky shafts keep their original path.

## Matched captures

1. Fix the game build, driver, resolution, render scale, weather, time of day, view distance and camera route. Disable frame generation, VSync and FPS caps for throughput measurements. Record GPU, power mode and all settings. Keep Hytale's own TAA off. Run native and RTX configurations separately and record the actual DLSS and ray reconstruction status.
2. Let assets finish loading. In the active shaderpack directory, create an empty file named `programs/_benchmark` during gameplay. On Linux, run `touch programs/_benchmark` there. The hook consumes the marker on reload. Wait for `PROFILE begin 200` in `hook.log`. The hook allows 120 warm-up frames and samples 200 frames with gaps for asynchronous query collection. For a single sample use `programs/_profile`.
3. Wait for `PROFILE complete` and save a copy of the log for each run. Discard aborted captures and check for shader errors. Repeat each route three times, alternating run order. From the repository run `python3 tools/gpu_report.py baseline.log candidate.log`. The report uses the last complete capture in each file. Confirm 200 frame samples. Pass statistics cover frames where the pass ran.
4. Record median and p95 frame time, individual pass times and rendered FPS. The report also shows median MapChunk draw calls and submitted vertex or index counts from the intercepted draw paths. These counts include instances and do not measure unique triangles. When [Horizons](horizons.md) is active, compare its GPU time separately. Compare the combined cost of lighting and the new shaft pass. Timestamps span successive PostEffectFS markers and can include idle time. The 110–120 rendered FPS goal corresponds to approximately 9.09–8.33 ms per frame. Confirm throughput independently with profiling off.

| Scene | Repeatable movement | Inspect |
| --- | --- | --- |
| Forest | Pan across sunlit branches and walk under canopy | Thin shadows, shaft shimmer and halos |
| Village | Pass lights at dusk and cross a tile boundary | Color, missing lights and cache expiry |
| Cave | Turn from darkness toward the exit | Ghosting and light leaks around occluders |
| Water | Cross the shoreline and submerge | Depth edges, underwater tint and history resets |
| Lava | Approach a dense field of emitters and turn away | Culling time, flicker and stale illumination |

Include stationary comparisons and matching motion clips. Test resizing, a camera cut, an odd-sized viewport and toggling each option mid-session. Keep the defaults unchanged until timings and image comparisons are available.

## Automated checks

Run `python3 tools/check_render_variants.py` after shader preparation with glslangValidator installed. It compiles both deferred passes across 128 combinations and the temporal and post-effect passes across 16 Frame Generation combinations. It also checks eight chunk vertex combinations and five Horizons shaders. Run `python3 -m unittest discover -s tools/linux_test` for the Linux tests.

On Linux with EGL and OpenGL development headers, run `python3 tools/linux_test/check_scatter.py`. It compares the actual GLSL builders with deterministic cache weights on a 97-row framebuffer. It checks all masks, wrapped coordinates and clearing after the light count drops. Exit 77 means no suitable OpenGL context. This fixture does not exercise real cache expiry or game presentation.
