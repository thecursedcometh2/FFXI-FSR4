# Validation

## Current evidence

| Area | Status | Evidence |
| --- | --- | --- |
| Reference investigation | Source audited | Clarity installer, defaults, presets and release material, with source inspection of Feeder, the OptiScaler fork, upstream OptiScaler, ReShade API and AMD backend. [Feasibility findings](docs/FEASIBILITY.md) |
| Frame contract and history | Implemented, compiled and unit tested | Linux CTest checks equal extents, jitter/velocity signs, provider classification, invalid timing and history resets. |
| FSR 3.1 / 4 Native AA probe | Both standalone GPU runs passed | User-reported Radeon RX 9070 XT runs selected AMD FSR 3.1.6 and 4.1.2. Each ran at 960×540 input and output, returned eight jitter phases, and passed 48 frame readbacks with exit code 0. |
| x64/x86 GPU transport probe | Standalone Windows GPU run passed | User-reported RX 9070 XT run verified color, depth guide, motion guide and output round trips at 64×32 and 128×72. It detected early child exit and a stalled child, then completed with exit code 0. |
| FFXI D3D11 pass trace | Loaded and captured one frame in FFXI | Two stationary captures completed with zero omissions on the 8,192-entry build. Their trace records match through the scene scaling draw. |
| Dependency and package scripts | Executed | PowerShell 7 fetched and verified pinned input files and both AMD DLLs, installed the DLL pair into a temporary probe directory, and assembled an archive that passed ZIP validation. |
| Actual FFXI Native AA | Blocked | The first FFXI trace identifies a candidate scene-to-output draw. Confirm its texture contents, UI boundary, depth alignment, and temporal inputs before integrating FSR. |
| Runtime IQ, stability and performance | Unverified | The standalone FSR 3.1 and FSR 4 runs verify dispatch and readback. Temporal image quality, stability and performance in FFXI remain unverified. |

GitHub Actions built both Windows targets with MSVC and packaged the validation tools. LLVM MinGW cross-builds also passed. [Successful Windows build](https://github.com/thecursedcometh2/FFXI-FSR4/actions/runs/46353760581) Both standalone shader entry points compiled to Shader Model 6.0 with DXC on Linux. The workflow checks the actual Shader Model 5.0 profiles with the Windows D3D compiler before packaging.

## Windows GPU checks

1. Build and stage both architectures, then run the standalone probe with `Backend=Off`, 48 frames, and a fresh capture directory. Keep the stdout, stderr and exit code. It should report nonconstant output and record the selected LUID.
2. Run `--interop`. Check the early-exit test, the simulated timeout, and the four color/depth/motion/output patterns in both dimensions. If using multiple adapters, repeat with each `--adapter`. A failure is evidence against using that exact format or driver path without an alternate shared format.
3. Add the verified AMD DLLs. Set `Fallback=Error` and test `Backend=FSR31` with `--frames 48 --capture captures/fsr31 --guides`. Require the effective name, the 960×540 Native AA report, jitter phase count, all frame readbacks, and process exit 0. Inspect the standard depth guide and red/green signed motion channels. Check the striping and foreground edge during motion and the cut midway through the run.
4. Run `Backend=FSR4` from a compatible adapter and driver with fresh captures. Compare the logged provider and guide output. Test a GPU or driver without an ML provider and check that explicit FSR 4 reports a failure. Repeat with `Backend=Auto` to observe the chosen provider. In a temporary probe copy without the runtime DLLs, test `Fallback=Original`. Expect a diagnostic and exit 3 if the rerun succeeds. A process exit after a GPU wait failure is code 2.
5. Compare original, FSR 3.1 and FSR 4 motion sequences at the same settings. The captures are linear PPM files. Use the same display transform for each sequence. Check the first still frames, slow camera pan, independently moving object, disoccluded stripe pattern and the hard cut. Keep sharpening off for the baseline. Output verification checks that the shader wrote pixels and that the scene changed. Temporal quality still needs motion review. GPU readback is for validation and its timing does not measure game overhead.

## Same-session FFXI capture pair

The latest `ReShade.log` contains a menu-closed frame followed by a menu-open frame from the same Ashita session. Both finished with zero omissions (4,371 and 4,446 recorded events). Resource and shader handles are local to this session.

| Menu closed lines | Menu open lines | Observation |
| --- | --- | --- |
| 121–4369 | 4494–8742 | Ignoring log prefixes, all 4,249 records match through the scaling draw. The source is the 4096×4096 scene target `13e1ef24` and the destination is the 2560×1440 intermediate `13f25424`. |
| 4370–4484 | 8743–8932 | The draw sequences diverge after scaling and before the first presentation copy. Summing the logged draw groups gives 1,114 draws with the menu closed and 1,318 with it open. |
| 4485–4491 | 8933–8939 | Identical final presentation records show the intermediate copied through a second 2560×1440 texture to the backbuffer, followed by one backbuffer draw. |

The scene scaling draw is the candidate insertion point for FSR before main-menu composition. This comparison places the menu-dependent work after scaling for the tested setup.

### F9 texture previews

The first F9 in-game run produced a matching scene and scaled image pair. The scene preview is 1536×1536 and the scaled preview is 1536×864. The add-on resized the previews for sharing. The F8 trace measured the game textures at 4096×4096 and 2560×1440, respectively.

The crate at the left, the cliff edges and the player character all remain visible at corresponding positions after scaling. The scene spans the widescreen output and is vertically squeezed relative to the square preview. Keeping the game's existing scaling draw would preserve this aspect mapping. The main menu is absent from both previews, while the overhead nameplate and its icon appear in both. Native AA at the scene boundary would therefore also process those world-space labels unless they are separated or accounted for.

These previews verify the sampled color at the boundary in this setup.

### Scene depth inspection

ReShade Generic Depth automatically picked the 2560×1440 depth target and DisplayDepth was black. Selecting the 4096×4096 D24S8 entry produced a usable DisplayDepth image. In a stationary color/depth pair, the character, nearest tower, scaffolding and cliff silhouettes align visually. The grayscale view shows nearby geometry darker and the distant cliffs and sky lighter. The nameplate is also visible in the diagnostic, so world-space labels still need consideration when integrating the temporal guides.

A matching F9 export also succeeded at the scene-scaling draw with DisplayDepth off. The 1536×1536 scene and depth previews show aligned silhouettes at the character, shrub, scaffolding and tower. The nameplate and icon are visible in the exported D24S8 depth, so the label writes depth in this scene. The 1536×864 scaled preview confirms the same composition after the scale draw. Preview dimensions are reduced for sharing. The depth BMP applies a contrast curve to device depth.

The direct readback and visual alignment are verified for this stationary frame. Projection reconstruction, projection jitter, and camera/object motion vectors remain unverified.

### F10 camera comparison

Both captures completed with 13 draw samples, 52 readable buffer slots and zero trace omissions. In slot 0 for matching world draws 10 and 26, rows 23–26 describe the same view transform within each frame and change after the tilt. The 3×3 rotation rows are orthonormal, and the translation equals the negative rotation applied to the camera position in row 30 within the precision of the log. Rows 15–18 vary by draw and are consistent with object transforms. The extended capture completed with 14 draw samples, 56 readable slots and zero omissions. Slot 0 rows 35–38 contain a right-handed perspective projection with negative view-space Z forward, clip W equal to negative view-space Z, and a D3D device-depth range of 0–1. The common matrix was present in 11 samples, including two draws using the same world shader. Its scales were approximately 1.08145 and 1.82292, with an inferred near plane of 0.1000 game units. Three later draws kept the same scales but used a slightly different depth coefficient, corresponding to a near plane around 0.1003. The projection should be taken from the world pass rather than whichever draw ran last.

The logged matrices identify the world view and perspective projection for this configuration. The next check is reconstructing and reprojecting pixels from actual device depth across moving frames, including how to handle separately moving objects and depth-writing labels. Applied jitter and in-game motion vectors remain unverified.

### Vertex shader projection inputs

The F10 assembly capture returned 15 draw samples, 60 readable buffer slots, eight complete vertex shader listings, and zero omissions. Seven sampled variants compute clip position by dotting the view-space vertex with slot 0 rows 35, 36, 37 and 38 for X, Y, Z and W, respectively. The common world shader explicitly applies object rows 15–18 and view rows 23–26 first. The eighth variant obtains clip X and Y from incoming screen coordinates and slot 0 row 2, and bypasses rows 35–38 for clip position. Shader handles are local to the capture. Slot 0 usage is DYNAMIC on all sampled draws.

For an offset of `(dx, dy)` in render pixels (positive X right, positive Y down), add `(2*dx/width) * row38` to row 35 and `(-2*dy/height) * row38` to row 36. This offsets clip X and Y by the corresponding fraction of clip W, leaving Z and W unchanged in the observed world shaders. A jitter test must account for draws that use screen coordinates and verify the applied sample displacement separately. No shader or projection was changed in this capture.

### Applied world jitter

The stationary backtick/F3 pair had identical logged camera transforms and projection inputs before the diagnostic patch. Frame 1 applied zero offsets. Frame 2 mirrored 2,277 buffer updates and applied the configured offset to all 2,261 eligible world draws. The fit to about 2.03 million smooth, non-far depth samples recovered a screen shift of +0.7497 pixels horizontally and −0.7500 pixels vertically in the native 4096×4096 render grid. The fit uses the original pixel positions of sampled depth values and rejects large residuals at discontinuities. At the requested offset the median residual fell from 89 to 0.2 packed depth counts.

This validates the controlled projection shift for the tested frame. It does not measure jitter sequence timing, ordinary frame overhead, dynamic object motion, or FSR accumulation in the game.

### F12 camera reprojection

Both captures saved the matching raw-depth and scene pair with 12 sampled draws, 48 readable buffer slots, and zero trace omissions each. For both frames, matching world draws 8 and 24 agreed on the view and projection. The projection stayed constant across the camera turn.

An offline check decoded the 24-bit depth samples and mapped each point through the source inverse view-projection and destination view-projection. It used the traced 4096×4096 viewport, the logged half-pixel offset and the export's nearest-pixel sampling. It compared every other sample in each direction. Among overlapping samples with valid device depth, 94.7% forward and 94.1% backward agreed with the destination depth within the tolerance of 3% in view-space distance (minimum denominator of one game unit). On all overlapping valid samples, the mean absolute error per 8-bit color channel fell from 23.4 to 7.7 counts forward and from 23.6 to 8.0 backward. The all-overlap color comparison includes depth mismatches and does not filter pixels by color.

This supports the screen-space convention and camera-only reprojection for static geometry on the tested setup. The captures are settled poses several seconds apart. They do not measure consecutive-frame motion, independently moving geometry or labels, jitter, or live FSR behavior.

### Consecutive camera frames

The backtick/F2 capture produced both frames on the same swap chain with one readable camera slot per frame. The capture names are 47 ms apart, which includes diagnostic work. Both sampled draw 8 and reported the same perspective projection and 4096×4096 viewport. The view matrix changed as the camera turned.

Using the offline test above, 99.38% of valid overlapping samples agreed with the destination depth in each direction. Mean absolute color error per channel on all valid overlapping samples fell from 13.63 to 9.26 counts forward and from 13.60 to 9.04 backward. Predicted displacement among depth-consistent samples was typically around one pixel in the 1536×1536 preview. This is evidence for the camera component of motion at a consecutive-frame interval. The D3D11 diagnostic also passed on a later two-frame capture. The second frame’s 768×768 vector grid covers the 4096×4096 scene. All 586,688 valid GPU vectors matched the independent double-precision CPU calculation within 0.0014 native render pixels; the 95th percentile error was 0.00064 pixel. The GPU and CPU rejected the same 3,136 invalid samples. This validates the diagnostic’s camera-only vectors and their current-to-previous direction and units. Independently moving geometry and applied jitter remain separate validation steps.

## First in-game Native AA test

Follow the [in-game install instructions](BUILDING.md#try-in-game-native-aa). Keep the tested launcher, dimensions and dgVoodoo2 settings for the first run. With the experiment enabled, record the effective provider and whether the first-frame message appears. Compare a still view and a slow camera pan with the experiment off and on. Note any blank frames, color shifts, trails or stalls. Save `ReShade.log`, including the frame timing summary and any disable message. The timing summary reports the interval between scene scaling draws and wall-clock time in guide preparation, CPU submission and output encoding. CPU submission includes waiting for the worker to acknowledge the queued frame. Compare the scene scaling interval or measured in-game FPS to evaluate the full frame cost. After three consecutive intervals of 100 ms or longer, the experiment switches itself off. Repeat with explicit providers after the first test succeeds.

### GPU timing comparison

Keep the same scene and graphics settings and leave Native AA enabled for at least five seconds. Confirm the log reports the game scene and Native AA input/output size separately, then check a still scene and a slow pan for changes in framing, aliasing and motion artifacts. Keep the game visible. The log emits `Experimental FSR GPU timings` from up to 24 frames after the first frame. D3D11 timestamps measure depth staging and guide generation, copies into the shared inputs, and output encoding. D3D12 timestamps measure FSR and its input transitions, then the copy and transitions into shared output. The log reports valid sample counts for each API. A zero sample count indicates unavailable measurements. Compare the log with the off/on FPS in the same scene. The stage timings exclude time waiting on queue dependencies. Check `Experimental FSR shared textures` for the actual direct input count and output path. For a matched copy-path comparison, set `SharedUav = 0` in `runtime.ini`, then turn the experiment off and back on. The default value of `1` attempts direct sharing.

## FFXI capture and acceptance gates

1. Confirm the original launcher and wrapper run on an unmodified game setup. Record OS, GPU, driver, launcher, dgVoodoo/ReShade versions, AA, window dimensions, aspect, viewport, background dimensions, UI size, and whether ReShade effects are already active.
2. Use F8 for frames with stationary gameplay, slow camera motion, independently moving characters, combat/particles, a zone transition, and a menu open. Repeat with distinct scene/present sizes and equal sizes. Retain the entire bounded trace between its begin and end markers.
3. Use a local D3D11 frame debugger to inspect the suspected scene-to-backbuffer copy or scale draw. Correlate bound RT/depth, view formats and viewport to resource contents. Check depth range and clears with a known object at varying distances. ReShade Generic Depth/DisplayDepth can visualize a candidate surface but does not prove its relationship to the scene color.
4. Inspect both sides of the proposed insertion point with names, target indicators, spells, chat, menus, maps, cursors and launcher overlays visible. Verify the source texture includes complete scene geometry while excluding UI. Establish where camera transforms, fixed-function and programmable shader constants, blend/depth state and projection conventions can be observed. Compare two frames of a camera pan and moving/skinned objects to derive expected current-to-previous motion.
5. Only after the capture gates pass, compare original FFXI, elevated background resolution, FSR 3.1 Native AA and FSR 4 Native AA with matched motion clips. Validate world/UI quality during foliage, water, weather, distant architecture, rapid panning, indoor scenes, combat, loading, teleport and cutscenes. Test resize, alt-tab, multiple monitors, any wrapper reset, missing runtime, helper exit/reconnect and extended sessions. Record CPU/GPU timing, frame pacing, memory, resource churn and synchronization peaks using the original frame-rate settings.
