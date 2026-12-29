<!-- Copyright (C) 2026 Lubos Dolezel -->

# Precision differences

Where the SPIR-V Iridium makes, or the pipeline Indium builds, is only close to
what Metal specifies. "Metal" means the Metal Shading Language specification
(MSL; section 8 gives the error bounds) and the Metal API documentation. None of
this has been measured against an Apple GPU.

| Operation | What Metal promises | What Indium gives | Where in the source |
| --- | --- | --- | --- |
| Fast math | With fast math off, NaN and infinity are supported and only contractions within a statement are allowed; with it on, their handling is undefined and the sign of a zero may be ignored (MSL 1.6.3 and 8.1). | Fast math flags are not carried over: no operation is marked `NoContraction` and `SignedZeroInfNanPreserve` is not requested, so the driver may contract and may mishandle NaN, infinity and -0 even in shaders built without fast math. | `src/iridium/air.cpp` |
| `half` arithmetic | `half` is IEEE binary16. | 16-bit SPIR-V floats. Half textures are read as float and narrowed. | `src/iridium/spirv.cpp` (`declareType`), `src/iridium/air.cpp` (`convertTexel`) |
| Trigonometric, exponential and logarithm functions | An error bound per function (MSL section 8). | The GLSL.std.450 instruction, at the accuracy of the Vulkan driver, which may be looser. | `src/iridium/air.cpp` (`translateAirIntrinsic`) |
| `pow` | x to the power y, `powr` is for x >= 0. With fast math both may be `exp2(y * log2(x))` (MSL 8.4). | Both are GLSL.std.450 `Pow`, which is undefined for x < 0, and for x = 0 with y <= 0. | `src/iridium/air.cpp` (`translateAirIntrinsic`) |
| Float to integer | Rounds toward zero; a NaN gives 0 (MSL 8.6). | `OpConvertFToS`/`OpConvertFToU`: rounds toward zero; a NaN or a value out of range gives whatever the driver gives. | `src/iridium/air.cpp` (`translateAirIntrinsic`) |
| Float to half | Rounds ties to even; numbers that are denormal as a half are kept (MSL 2.23 and 8.6). | `OpFConvert` with no rounding mode: the driver chooses. | `src/iridium/air.cpp` |
| Sampler LOD bias | `MTLSamplerDescriptor.lodBias` is added to the level of detail. | The bias is clamped to the device's `maxSamplerLodBias`. | `src/indium/sampler.cpp` |
| Line and point coverage | Metal rasterizes lines and points; `[[point_size]]` gives a point's size. | Vulkan's rasterization rules with a line width of 1; pixels at the edges may differ. | `src/indium/render-pipeline.cpp` |
| Tessellation factor rounding | `MTLTessellationPartitionMode` says how factors are rounded. | Tessellation is not implemented, so nothing is rounded. | - |
