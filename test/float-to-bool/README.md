# float-to-bool

Compute kernels that convert floating point to AIR's `i1`, which Iridium translates to a SPIR-V
boolean: `fptoui` and `fptosi` from `float` and `half` to `i1`, and from `<2 x float>` to `<2 x i1>`.
The SPIR-V float-to-integer instructions cannot produce a boolean, so these convert to a 32-bit
integer and compare it with zero. LLVM truncates toward zero, so 0.5 converts to false. The host
compares every result with that, using only inputs whose result LLVM defines.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/float-to-bool.ll` is hand-written AIR, and
`float-to-bool.metallib` wraps it in the MTLB container Iridium reads:

    llvm-as shadersrc/float-to-bool.ll -o float-to-bool.air
    ../air-ops/make-metallib.py float-to-bool.air float-to-bool.metallib kernel:float_to_bool_unsigned kernel:float_to_bool_signed

Assemble it with the oldest LLVM Iridium supports (LLVM 19), since bitcode written by a newer LLVM
may not be readable by an older one. The checked-in file was assembled with LLVM 23, the only one
available when it was written; the kernels avoid `nocapture`, which LLVM 23 rewrites to `captures(none)`, so
older readers are more likely to load it.
