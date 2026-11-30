# FFXI-FSR4

The project targets temporal Native AA for Final Fantasy XI using AMD FSR 3.1 and FSR 4. The Windows validation package includes a standalone probe and an opt-in, camera-only Native AA experiment for the tested D3D11 game setup. [Try in-game Native AA](BUILDING.md#try-in-game-native-aa)

| Tool | Purpose |
| --- | --- |
| `ffxi-fsr-probe.exe` (x64) | Runs the official AMD runtime on a controlled D3D12 scene at 960×540 in and out. It also runs the graphics resource-sharing tests. |
| `ffxi-share-client.exe` (x86) | Imports the host's GPU resources in D3D11 and exercises the shared fence and process boundary. |
| `ffxi-pass-trace.addon32` (x86) | Collects D3D11 diagnostics through ReShade and can feed the opt-in Native AA worker. |
| `ffxi-fsr-runtime.exe` (x64) | Runs the AMD provider on the in-game scene at its current render resolution. |

[Beginner’s Windows build and installation tutorial](BUILDING.md) · [Reference feasibility audit](docs/FEASIBILITY.md) · [Architecture](ARCHITECTURE.md) · [Compatibility](COMPATIBILITY.md) · [Validation procedures](TESTING.md)

For the standalone probe, the default INI selects Native AA and prefers a verified FSR 4 provider, then FSR 3.1. The probe reports the effective provider, dimensions, and output evidence. The original-render comparison mode uses the probe's own rasterizer.
