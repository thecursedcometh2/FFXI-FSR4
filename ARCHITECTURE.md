# Architecture

## Implemented validation paths

```text
Standalone x64 D3D12 raster scene
  → linear SDR color + device depth + previous-position vectors
  → official AMD FSR API loader and effective provider
  → equal-size UAV output → offline readback

x64 D3D12 interop probe
  → same-adapter shared textures + NT fence
  ↔ x86 D3D11 child → verified return copy

FFXI x86 → dgVoodoo2 D3D11 → ReShade pass trace → ReShade.log
```

The test scene draws a striped background and an independently moving foreground plane. Both use the same perspective projection. The vertex shader applies the SDK jitter query as clip-space translation before rasterization. The motion vectors use unjittered projections and point from the current to previous screen position in pixels, with positive y down. Color is linear SDR RGBA8. The depth guide is standard D3D depth in R32_FLOAT with near 0.1 and far 100. Motion uses RG16_FLOAT. The output is 960×540 RGBA8. The probe uses automatic exposure, leaves sharpening disabled by default, and supplies a deterministic 60 Hz test interval. It starts with still geometry, then pans, moves the foreground separately and simulates a cut. It resets history at the first frame and cut. The portable history logic also invalidates a gap, repeated frame, extent change, generation change, or external invalidation.

The x64 test explicitly selects a D3D12 adapter. Capability selection uses the AMD runtime's provider enumeration, optional version override, effective-provider query and Native AA resolution query. It verifies provider family and queries jitter phase count before recording work. Auto attempts FSR 4, then FSR 3.1. The standalone fallback records the error and reruns the original rasterizer when configured. Capture readback is offline and no presentation window is used.

The diagnostic add-on logs D3D11 immediate-context render-target and depth bindings, viewport, depth clears, copies, pixel-shader slot 0 textures, and draw groups with per-capture shader, blend, and depth-state handles. It arms on an F8 edge in the foreground window and emits at the next present. It caps output at 4096 entries per capture and reports omissions. It observes only the published ReShade API. A trace helps choose where to inspect actual textures and projections in a frame debugger.

## Interoperability test protocol

`ffxi-share-v1` is a one-request test protocol. The x64 probe launches its own x86 child and hands it exactly three inherited NT handles through a Windows process attribute handle list.

| Field | Encoding |
| --- | --- |
| Protocol marker | ASCII `ffxi-share-v1` |
| Adapter LUID | Decimal low and high unsigned 32-bit words |
| Input, output, fence | Three decimal inherited handle values |
| Completion ticket | Decimal 64-bit integer, 2 in this test |
| Operation | `copy`, `abort`, or `stall` |

The producer fills the input, clears the output, transitions both to COMMON, and signals ticket 1. It waits for that ticket before launching its child. The child opens the exact adapter by LUID, validates both imported texture descriptions, performs a GPU copy, signals ticket 2 and exits after completion. The producer validates the child exit status, fence progress, and test pixels. An early-exit child leaves ticket 1 untouched. A simulated stalled peer triggers a 500 ms timeout and termination. A fresh launch recovers using the still producer-owned resources. Each x64 GPU wait is bounded at five seconds. Each normal peer launch is bounded at eight seconds and followed by termination of the diagnostic child if it stalls. CPU readback is for pixel verification only.

## Production boundary

The production candidate pairs a verified x86 capture point with an x64 host and the same official D3D12 API. The host will need a persistent versioned protocol, resource generations, fenced slots, handshake/teardown, and bounded asynchronous output selection. The interop test transfers uncompressed typed GPU textures by inheritance. It does not establish production latency, asynchronous ownership, or game-side handle export. Legacy depth-stencil buffers may require an extraction pass to R32_FLOAT. Keep FSR's UAV private if a driver cannot share it with D3D11, and copy to a compatible shared return surface.

The default game path remains original rendering. Before enabling projection jitter, establish a reliable per-frame readiness decision and preserve an original-render path on missing or invalid guides. That requires a verified FFXI scene boundary and reversible projection interception. Rejecting a jittered frame after rendering cannot by itself restore an unjittered scene. See [the feasibility audit](docs/FEASIBILITY.md) for the unresolved production inputs and alternative approaches.
