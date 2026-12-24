# one-component-vectors

A kernel that computes with LLVM vectors of one component: it builds one with `insertelement`, adds to it, widens it
and narrows a wider one with `shufflevector`, shuffles two of them into a two-component vector, reads them with
`extractelement` and reinterprets them with `bitcast`. SPIR-V has no vectors of one component, so Iridium translates
such a vector as its element; the test checks the values the kernel stores and that the translation passes spirv-val.

`one-component-vectors.metallib` is built from the hand-written `shadersrc/one-component-vectors.ll`:

    llvm-as-19 shadersrc/one-component-vectors.ll -o one-component-vectors.air
    ../air-ops/make-metallib.py one-component-vectors.air one-component-vectors.metallib kernel:one

Provenance: written for this test from the LLVM language reference (vector types, `insertelement`, `extractelement`,
`shufflevector`, `bitcast`) and the SPIR-V specification (OpTypeVector has 2 to 4 components, or more with
capabilities Vulkan doesn't have).
