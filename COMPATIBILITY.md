# Compatibility

| Component | Documented target | Project validation |
| --- | --- | --- |
| FSR 3.1.6, SDK 2.4.0 | D3D12 shader-capable GPUs from AMD, NVIDIA, and Intel that satisfy AMD's requirements. AMD lists Shader Model 6.2 support and CS 6.6 shaders. | Provider selection and dispatch code cross-compiled. GPU tests pending. |
| FSR Upscaling 4.1.2, SDK 2.4.0 | Radeon RX 9000, RX 7000 and RX 6000 GPUs plus the specific Ryzen AI Max, AI 9 and Z2 models named in AMD's compatibility table and 2.4.0 notes. A driver that exposes a compatible provider on the selected adapter is required. | No SKU or driver tested. The probe queries the runtime and avoids vendor-ID or generation-based eligibility assumptions. |
| Windows 11 x64 | D3D12, D3D11.4 fences, x86 application support | Initial target. Native execution pending. |
| Windows 10 x64 | AMD lists Windows 10 for these upscalers. The build uses the Windows SDK and relies on D3D11 fence interfaces for interoperability. | Exact build/driver combinations pending. |
| dgVoodoo2 D3D11 | Clarity targets dgVoodoo2 2.87.5 and documents launcher-specific behavior. | Original wrapper is user-supplied. No runtime test. |
| Full add-on ReShade x86 | Trace is built against 6.7.3, API version 18. | x86 cross-compiled. Load and callback behavior pending. |
| Retail PlayOnline, Windower 4, Ashita 4 | D3D11 via dgVoodoo2, with launcher-owned configuration. | All three unverified. Collect separate traces. Retail handoff is a known point of failure in the reference stack. |
| Multiple monitors and adapters | Probe matches adapter LUID. Trace captures a foreground D3D11 swapchain. | Hybrid and multi-monitor runtime behavior pending. |

AMD's SDK release notes and current GPUOpen table include RX 6000 support. The SDK's technique page still lists RX 7000/RX 9000 in one quality-modes paragraph. Use the release-specific documentation and effective-provider query as evidence for the installed runtime. The 26.10.1 minimum in the release notes applies to driver-assisted Frame Generation pacing; it is not a driver floor established here for the upscaler. [AMD SDK 2.4.0 release notes](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0) · [AMD FSR Upscaling hardware table](https://gpuopen.com/amd-fsr-upscaling/)
