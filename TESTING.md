# Validation

## Current evidence

| Area | Status | Evidence |
| --- | --- | --- |
| Reference investigation | Source audited | Clarity installer, defaults, presets and release material, with source inspection of Feeder, the OptiScaler fork, upstream OptiScaler, ReShade API and AMD backend. [Feasibility findings](docs/FEASIBILITY.md) |
| Frame contract and history | Implemented, compiled and unit tested | Linux CTest checks equal extents, jitter/velocity signs, provider classification, invalid timing and history resets. |
| FSR 3.1 / 4 Native AA probe | Implemented and x64 Windows cross-compiled | Pinned official API declarations, device provider queries, dispatch, and validation code are in place. Shader execution and GPU readback are unverified. |
| x64/x86 GPU transport probe | Implemented and Windows cross-compiled | Inherited handles, LUID match, texture and fence checks, child exit and timeout detection, recovery, and test-pixel validation. No Windows GPU run. |
| FFXI D3D11 pass trace | Loaded and captured one frame in FFXI | Two stationary captures completed with zero omissions on the 8,192-entry build. Their trace records match through the scene scaling draw. |
| Dependency and package scripts | Executed | PowerShell 7 fetched and verified pinned input files and both AMD DLLs, installed the DLL pair into a temporary probe directory, and assembled an archive that passed ZIP validation. |
| Actual FFXI Native AA | Blocked | The first FFXI trace identifies a candidate scene-to-output draw. Confirm its texture contents, UI boundary, depth alignment, and temporal inputs before integrating FSR. |
| Runtime IQ, stability and performance | Unverified | Cloud execution is Linux without Windows D3D, a GPU device, or FFXI. |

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

The scene scaling draw is the candidate insertion point for FSR before menu composition. This comparison places the menu-dependent work after scaling for the tested setup. Use the [F9 image capture](BUILDING.md#capture-the-scene-as-images-with-f9) to inspect whether nameplates or other interface elements are present in the source and to compare it with the 16:9 intermediate. The image path is Windows cross-compiled and still needs its first in-game run. Projection jitter and motion vectors remain unverified.

## FFXI capture and acceptance gates

1. Confirm the original launcher and wrapper run on an unmodified game setup. Record OS, GPU, driver, launcher, dgVoodoo/ReShade versions, AA, window dimensions, aspect, viewport, background dimensions, UI size, and whether ReShade effects are already active.
2. Use F8 for frames with stationary gameplay, slow camera motion, independently moving characters, combat/particles, a zone transition, and a menu open. Repeat with distinct scene/present sizes and equal sizes. Retain the entire bounded trace between its begin and end markers.
3. Use a local D3D11 frame debugger to inspect the suspected scene-to-backbuffer copy or scale draw. Correlate bound RT/depth, view formats and viewport to resource contents. Check depth range and clears with a known object at varying distances. ReShade Generic Depth/DisplayDepth can visualize a candidate surface but does not prove its relationship to the scene color.
4. Inspect both sides of the proposed insertion point with names, target indicators, spells, chat, menus, maps, cursors and launcher overlays visible. Verify the source texture includes complete scene geometry while excluding UI. Establish where camera transforms, fixed-function and programmable shader constants, blend/depth state and projection conventions can be observed. Compare two frames of a camera pan and moving/skinned objects to derive expected current-to-previous motion.
5. Only after the capture gates pass, compare original FFXI, elevated background resolution, FSR 3.1 Native AA and FSR 4 Native AA with matched motion clips. Validate world/UI quality during foliage, water, weather, distant architecture, rapid panning, indoor scenes, combat, loading, teleport and cutscenes. Test resize, alt-tab, multiple monitors, any wrapper reset, missing runtime, helper exit/reconnect and extended sessions. Record CPU/GPU timing, frame pacing, memory, resource churn and synchronization peaks using the original frame-rate settings.
