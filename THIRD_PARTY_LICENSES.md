# Third-party licenses

| Component | Use | License and distribution |
| --- | --- | --- |
| AMD FSR SDK 2.4.0 API headers | Compile-time API declarations and inline helpers | MIT notices are included in the pinned headers. The SDK license and header copyright are included in the validation package. |
| AMD x64 loader and upscaler DLLs | Optional standalone runtime | Official signed files are fetched separately from the pinned AMD source release and checked by SHA-256. SDK license terms distinguish source and binary files and must accompany any permitted binary redistribution. |
| ReShade 6.7.3 | Header-only add-on API | API headers identify BSD-3-Clause or MIT. The package includes ReShade's license and the API header copyright notice. ReShade itself is obtained separately. |
| Clarity, OptiScaler, OptiScaler_DLSSNR | Research references | GPL-3.0 source and packaging, with separate notices for bundled components. This project does not ship their code or DLLs. |
| DLSS5-Feeder, Shader Toggler, VORT | Research references | MIT, with upstream dependency notices where applicable. This project does not ship their code or shaders. |
| dgVoodoo2 | User-supplied wrapper for FFXI diagnostics | Freeware under Dege's published terms. This project does not ship it. |

See the [dependency lock](scripts/dependencies.json), [AMD SDK license](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/docs/license.md), [ReShade license](https://github.com/crosire/reshade/blob/4a50d1eddace85734871d91792ff214f13f66c01/LICENSE.md), and [Clarity's dependency notices](https://github.com/OpMoonRise2/FFXI-DLSS5-Clarity/tree/v1.3.3/licenses).
