# int-to-pointer

A kernel that makes device and constant addresses from integers with `inttoptr`: it reads 64-bit addresses (a
buffer's `gpuAddress` plus an offset) from a table and loads through them, and it computes an address from a buffer
argument's integer and a zero-extended 32-bit offset and loads through it as a constant pointer. The host checks the
sum each thread writes. A device or constant address is a physical address, so the integer converts to a physical
pointer.

`int-to-pointer.metallib` is built from the hand-written `shadersrc/int-to-pointer.ll`:

    llvm-as-19 shadersrc/int-to-pointer.ll -o int-to-pointer.air
    ../air-ops/make-metallib.py int-to-pointer.air int-to-pointer.metallib kernel:int_to_pointer

Provenance: written for this test from the LLVM Language Reference (`inttoptr`, zero extension of a narrower
integer) and the Metal Shading Language specification (device and constant pointers; `gpuAddress` is the address a
shader sees). No Metal compiler output was used.
