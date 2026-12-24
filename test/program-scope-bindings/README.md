# program-scope-bindings

MSL 3.2 lets a buffer, texture or sampler be declared at program scope with a binding attribute
(`device const uint* values [[buffer(1)]];` outside any function). In AIR such a resource is a global variable
that the code loads the resource from, and `!air.global_bindings` pairs the global with the description an argument
with the same attribute would have.

The kernel here reads a buffer, a second global bound to the same buffer index, a texture by coordinate (in a
helper function), a sampled texture and a sampler, all bound at program scope, and writes what it read to its only
argument, a texture. The sampled texture's global holds it in a structure of one member, and the code loads the
member alone. One more global has a binding but is never loaded, and must not become a binding of the
function. The test binds the resources at their indices and checks the written texel. Iridium used to refuse the
function, since a texture loaded from a global is not a texture argument.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/program-scope-bindings.ll` is hand-written AIR, and
`program-scope-bindings.metallib` wraps it in the MTLB container Iridium reads:

    llvm-as-19 shadersrc/program-scope-bindings.ll -o program-scope-bindings.air
    ../air-ops/make-metallib.py program-scope-bindings.air program-scope-bindings.metallib kernel:read_program_scope

The shape of the AIR (a global per resource, the `air.global_binding` entries, the descriptions) follows the
description of program-scope bindings in the documentation of the x86sim project
(<https://github.com/x86sim/x86sim>, docs/METAL.md at commit 27abeb3).
