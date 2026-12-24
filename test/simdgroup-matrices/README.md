# simdgroup-matrices

A kernel that uses 8x8 simdgroup matrices of `float` and `half`: `simdgroup_load` from device and threadgroup memory,
with a row length, an origin and transposed; `simdgroup_store`, also transposed; a diagonal matrix
(`simdgroup_float8x8(1)`), a filled one (`make_filled_simdgroup_matrix`) and `simdgroup_multiply_accumulate`. It also
reads `thread_elements()` and calls `air.get_simdgroup_size` (which the MSL headers use for
`simd_shuffle_and_fill_down`/`_up` without a modulo). One threadgroup of 32 threads runs it. The host checks the results
against what the specification defines; `get_simdgroup_size` has to equal `[[threads_per_simdgroup]]`, and
`thread_elements()` of lane `l` has to be elements `2l` and `2l + 1` in row order (the layout is the implementation's
choice, and this is iridium's).

`simdgroup-matrices.metallib` is built from the hand-written `shadersrc/simdgroup-matrices.ll`:

    llvm-as shadersrc/simdgroup-matrices.ll -o simdgroup-matrices.air
    ../air-ops/make-metallib.py simdgroup-matrices.air simdgroup-matrices.metallib kernel:simdgroup_matrices

Provenance: written for this test from the Metal Shading Language specification (SIMD-group matrix functions). The AIR
call forms (the 64-component vectors, and the size, stride and origin operands as two-component vectors) were
observed by compiling MSL written for this purpose with Apple's Metal compiler.
