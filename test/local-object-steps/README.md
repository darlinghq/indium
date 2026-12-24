# local-object-steps

Compute kernels that address a local array the way LLVM does, by stepping pointers rather than by naming every
index from the array itself:

- `copy_span`: an `llvm.memcpy` from constant memory into element `i` of a local array of `float4`, three elements
  long, and from there to device memory, so the copies go on past the element they start at;
- `element_steps`: a pointer to element `i` of a local `float` array, stepped by its first index and by a constant
  number of bytes (as LLVM writes a constant offset) to the elements after it;
- `member_steps`: a pointer to a member of element `i` of an array of structs, stepped by a whole element to the
  same member of the next element and by four bytes to the next member;
- `local_addresses`: a local array that holds two buffer addresses, one of which is loaded back by a run-time index
  and read through.

A local object has no address in SPIR-V, so Iridium expresses each step in the object's own access chain. The test
runs every kernel once with the index 1 and compares the floats it wrote with what `shadersrc/local-object-steps.ll`
says it computes.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/local-object-steps.ll` is hand-written AIR, and the .metallib wraps it in
the MTLB container Iridium reads:

    llvm-as-19 shadersrc/local-object-steps.ll -o local-object-steps.air
    ../air-ops/make-metallib.py local-object-steps.air local-object-steps.metallib kernel:copy_span kernel:element_steps kernel:member_steps kernel:local_addresses

The semantics of `getelementptr` and `llvm.memcpy` are those of the LLVM Language Reference Manual
(<https://llvm.org/docs/LangRef.html>).
