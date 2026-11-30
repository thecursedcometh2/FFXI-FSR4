# FFXI-FSR4

The project targets temporal Native AA for Final Fantasy XI using AMD FSR 3.1 and FSR 4. This checkout provides the Windows validation tools and an in-game diagnostic add-on. In-game Native AA is blocked on capturing a verified pre-UI scene, actual projection jitter, aligned depth, and usable motion vectors from FFXI.

| Tool | Purpose |
| --- | --- |
| `ffxi-fsr-probe.exe` (x64) | Runs the official AMD runtime on a controlled D3D12 scene at 960×540 in and out. It also runs the graphics resource-sharing tests. |
| `ffxi-share-client.exe` (x86) | Imports the host's GPU resources in D3D11 and exercises the shared fence and process boundary. |
| `ffxi-pass-trace.addon32` (x86) | Logs one frame of D3D11 pass metadata through a full add-on build of ReShade. It leaves game rendering untouched. |

[Beginner’s Windows build and installation tutorial](BUILDING.md) · [Reference feasibility audit](docs/FEASIBILITY.md) · [Architecture](ARCHITECTURE.md) · [Compatibility](COMPATIBILITY.md) · [Validation procedures](TESTING.md)

For the standalone probe, the default INI selects Native AA and prefers a verified FSR 4 provider, then FSR 3.1. The probe reports the effective provider, dimensions, and output evidence. The original-render comparison mode uses the probe's own rasterizer.
