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

The diagnostic add-on logs D3D11 immediate-context render-target and depth bindings, viewport, depth clears, copies, pixel-shader slot 0 textures, and draw groups with per-capture shader, blend, and depth-state handles. It arms on an F8 edge in the foreground window and emits at the next present. It caps output at 8192 entries per capture and reports omissions. It observes only the published ReShade API. A trace helps choose where to inspect actual textures and projections in a frame debugger.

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

## In-game Native AA experiment

The ReShade add-on stages dgVoodoo2's write-discard constant uploads in CPU memory during the live experiment and copies each upload to the original D3D11 mapping before unmap. The add-on uses those staged constants to apply the AMD provider's jitter to eligible world draws. At the observed scene scaling draw, the add-on resamples scene color and selects the nearest source depth for each pixel at the scaling target size. It reconstructs camera-only motion from consecutive views in source coordinates and converts it to target pixel units. The add-on converts the SDK jitter in target pixels to the corresponding source projection offset. An x64 D3D12 worker shares the four textures with the x86 add-on on the same adapter and keeps AMD history between requests. Where the driver supports shared unordered-access views, the add-on writes guides into the shared inputs and the worker dispatches directly into the shared output. Each input can fall back to a private UAV and a copy. The worker also supports a private output UAV and a copy. If the add-on cannot initialize the shared UAV path, it retries with copy-compatible textures. The add-on encodes the result and substitutes it for the scene input to that draw, then restores the original shader resource.

The add-on starts the worker on demand with a versioned shared-memory channel and uses one fenced frame in flight. The worker warms up the selected AMD provider before the add-on begins jittering. For each frame the worker acknowledges once it has queued the D3D12 output signal. The add-on waits up to 50 ms for that acknowledgement. It then queues a D3D11 GPU fence wait before encoding and sampling the same frame. The worker drains the acknowledged frame before reusing its command allocator or handling a stop request. If submission fails, the original scene input remains available, although geometry already jittered that frame keeps its subpixel offset. A graphics device hang after submission depends on system device recovery. Motion for independently moving objects, performance at 4096×4096, color encoding, UI coverage and recovery across game transitions still need in-game validation. See the [feasibility audit](docs/FEASIBILITY.md) for earlier investigation.

### FSR 4 dispatch cost

AMD identifies output resolution as the main driver of model execution time. The first Native AA path used the entire 3072×3072 scene as both input and output. The current path reduces that dispatch pixel count by 61% in the traced 2560×1440 setup. FFXI still renders geometry at its configured scene size. The add-on maps the full scene through normalized coordinates and supplies the result at the existing scaling draw before UI composition. Bilinear color resampling and nearest depth can give different edge coverage and need visual validation. AMD's RX 9070 XT reference is 1.316 ms at 3840×2160 in Performance mode at peak clocks with sharpening disabled. This build already disables sharpening and uses Native AA. [AMD FSR 4 integration and performance documentation](https://gpuopen.com/manuals/fsr_sdk/techniques/super-resolution-ml/#performance)

The output is consumed by the next scaling draw, so a compute queue alone cannot overlap that draw with FSR. A queue change is worth evaluating if timing traces identify independent graphics work that can execute before the draw consumes the result. Radeon GPU Profiler can inspect queue overlap and pipeline stalls on the D3D12 worker. [AMD RDNA performance guidance](https://gpuopen.com/learn/rdna-performance-guide/#async-compute) · [Radeon GPU Profiler](https://gpuopen.com/rgp/)
