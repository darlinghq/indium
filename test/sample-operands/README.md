# sample-operands

A kernel that samples textures with the operand forms Apple's compiler emits: samples of `depth2d` and `depth2d_array`
(whose calls have an integer before the coordinates) with an offset only known at run time and an explicit level,
and with a constant offset; `sample_compare` of a `depth2d`, whose reference value follows the coordinates; and a
sample of a `texture2d` with `gradient2d` and a constant offset. One thread runs it with nearest filtering and a
comparing sampler ("less"), and the host checks that each sample reads the texel the coordinates and the offset name.

`sample-operands.metallib` is built from the hand-written `shadersrc/sample-operands.ll`:

    llvm-as shadersrc/sample-operands.ll -o sample-operands.air
    ../air-ops/make-metallib.py sample-operands.air sample-operands.metallib kernel:sample_operands

Provenance: written for this test from the Metal Shading Language specification (texture sample functions, offsets,
`level`, `gradient2d`, `sample_compare`). The AIR call forms (the operand order, the integer before the coordinates of
a depth sample, the gradients followed by a minimum LOD, a flag and the offset) were observed by compiling MSL written
for this purpose with Apple's Metal compiler.
