<!-- Copyright (C) 2026 Lubos Dolezel -->

# Texture LOD readback

The test draws a quad with known texture-coordinate gradients. It checks all texture types in `lod.metal` with magnification, fractional minification, and minification above the last level. Each case runs with nearest, linear and disabled mip filtering, with and without sampler LOD clamps.

`lod-3.2.metallib` was compiled from `lod.metal` as Metal 3.2. The same test also uses an mslc build of that file. Regenerate the mslc fixture with `mslc -V -o lod-source.spv.bin lod.metal`.
