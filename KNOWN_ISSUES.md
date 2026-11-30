# Known limitations

- The opt-in game path needs its first Windows gameplay validation. It assumes the traced scene scaling draw, standard device depth, and sRGB-encoded scene color.
- No independent validation establishes that a ReShade-timed capture excludes menus, nameplates, target markers, or UI drawn with world shaders. Equal scene and presentation allocations can defeat matching by dimensions.
- Camera-only reconstruction from depth and a transform cannot describe independently moving geometry or animation. Image-space flow can mis-track thin geometry and transparency. Both need measured validation before use in production.
- The standalone test uses opaque layers and authored motion. It does not evaluate reactive masks, translucency, launcher overlays, disocclusion behavior in FFXI, or gameplay frame pacing.
- The experimental path waits on the render thread for one GPU frame at a time. Sustained performance and device recovery need validation at game resolution.
- The probe implements Native AA. Quality, Balanced and Performance are outside this validation stage.
- The game publisher has not authorized these tools in any evidence reviewed here. The trace does not access game logic, networking, or account authentication.
