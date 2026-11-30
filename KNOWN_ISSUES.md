# Known limitations

- FFXI integration is diagnostic-only. It does not capture the game's projection matrices, export temporal textures, insert jitter, or dispatch FSR in game.
- No independent validation establishes that a ReShade-timed capture excludes menus, nameplates, target markers, or UI drawn with world shaders. Equal scene and presentation allocations can defeat matching by dimensions.
- Camera-only reconstruction from depth and a transform cannot describe independently moving geometry or animation. Image-space flow can mis-track thin geometry and transparency. Both need measured validation before use in production.
- The standalone test uses opaque layers and authored motion. It does not evaluate reactive masks, translucency, launcher overlays, disocclusion behavior in FFXI, or gameplay frame pacing.
- The interop test opens textures in the x64-producer to x86-consumer direction and reads the D3D11 write back in D3D12. Production GPU ownership, sustained operation, timeout policy in the render thread, UAV interoperability and device recovery need further work.
- The probe implements Native AA. Quality, Balanced and Performance are outside this validation stage.
- The game publisher has not authorized these tools in any evidence reviewed here. The trace does not access game logic, networking, or account authentication.
