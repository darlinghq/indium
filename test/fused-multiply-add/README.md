# fused-multiply-add

A compiler may contract `a * b + c` in a shader into LLVM's `llvm.fmuladd` intrinsic, and MSL's `fma()` can reach the
AIR as `llvm.fma`. The check authors a fragment function that calls both on a scalar and a four-element float vector,
translates it, validates the SPIR-V for Vulkan 1.3 and expects one GLSL.std.450 `Fma` per call.

Before Iridium translated these intrinsics, a library that used them failed to load with "Unsupported function call".
