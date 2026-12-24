# integer-saturation

A kernel that calls `absdiff`, `addsat` and `subsat` of scalars and of vectors of 8, 16, 32 and 64-bit integers, signed
and unsigned (`air.abs_diff`, `air.add_sat`, `air.sub_sat`), LLVM's saturating intrinsics (`llvm.uadd.sat`,
`llvm.usub.sat`, `llvm.sadd.sat`, `llvm.ssub.sat`), `llvm.memset` of device memory (an odd length at an odd offset with
a byte only known at run time, zeros, and a pattern in words) and of threadgroup memory, and `llvm.assume`. One thread
runs it; the operands include each type's extremes. The host checks the results against what the specification
defines: `absdiff` is the magnitude of the difference, which always fits the unsigned type of the width, and the
saturating functions clamp the exact result to the type's range.

`integer-saturation.metallib` is built from the hand-written `shadersrc/integer-saturation.ll`:

    llvm-as shadersrc/integer-saturation.ll -o integer-saturation.air
    ../air-ops/make-metallib.py integer-saturation.air integer-saturation.metallib kernel:integer_saturation

Provenance: written for this test from the Metal Shading Language specification (integer functions) and the LLVM
language reference (saturation arithmetic intrinsics, `llvm.memset`, `llvm.assume`). The AIR call names were observed
by compiling MSL written for this purpose with Apple's Metal compiler.
