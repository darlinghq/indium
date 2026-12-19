# nonuniform-air-dispatch

`dispatchThreads:threadsPerThreadgroup:` over a grid that is not a multiple of the threadgroup size, for kernels
that come as AIR. The kernels mark the slot of their own thread, so the host sees exactly which threads ran, in one,
two and three dimensions, with and without a branch in the entry block, and for a whole number of threadgroups.
A kernel with a threadgroup barrier keeps all the threads of a threadgroup alive, so the dispatch is refused for a
grid that cuts a threadgroup.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/nonuniform-air-dispatch.ll` is hand-written AIR, and
`nonuniform-air-dispatch.metallib` wraps it in the MTLB container Iridium reads:

    llvm-as shadersrc/nonuniform-air-dispatch.ll -o nonuniform-air-dispatch.air
    ../air-ops/make-metallib.py nonuniform-air-dispatch.air nonuniform-air-dispatch.metallib kernel:mark1D kernel:mark2D kernel:mark3D kernel:mark_branch kernel:mark_barrier kernel:mark_grid_size

Assemble it with the oldest LLVM Iridium supports (LLVM 19), since bitcode written by a newer LLVM
may not be readable by an older one.
