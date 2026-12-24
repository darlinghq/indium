# simd-vectors

A kernel that calls simdgroup and quad-group functions on vectors: `quad_shuffle` and `quad_shuffle_down` of a
`float4`, `quad_shuffle_xor` of a `half2`, `simd_xor` of a `uint2`, `simd_sum` of a `float2` and `simd_max` of an
`int2`. It also calls `simd_is_first`. One threadgroup of four threads runs it, so those threads are the active
lanes of their simdgroup and form one quad-group. The host checks each thread's results against what the
specification defines.

`simd-vectors.metallib` is built from the hand-written `shadersrc/simd-vectors.ll`:

    llvm-as-19 shadersrc/simd-vectors.ll -o simd-vectors.air
    ../air-ops/make-metallib.py simd-vectors.air simd-vectors.metallib kernel:simd_vectors

Provenance: written for this test from the Metal Shading Language specification (SIMD-group and quad-group
functions, which take scalar and vector types, and `simd_is_first`). The AIR call forms follow the other hand-written
simdgroup tests in this directory.
