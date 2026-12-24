# min-max-intrinsics

A kernel applies the LLVM minimum, maximum and absolute value intrinsics that compiled AIR can contain to operands
read from buffers, and the test checks the stored results:

- `llvm.minnum`, `llvm.maxnum` (IEEE minNum and maxNum: a NaN operand gives the other operand), on `float` and on
  `<2 x half>`;
- `llvm.minimum`, `llvm.maximum` (a NaN operand gives NaN, and -0 is below +0), on `float` and on `<2 x half>`;
- `llvm.minimumnum`, `llvm.maximumnum` (like minnum and maxnum, with -0 below +0), on `float`;
- `llvm.smin`, `llvm.smax`, `llvm.umin`, `llvm.umax` and `llvm.abs` on `i32` and `i16`.

Iridium refused all of them ("Unsupported function call"). The semantics are those of the LLVM Language Reference
Manual (<https://llvm.org/docs/LangRef.html>). NaN results are checked as NaNs, not by their bits, and the sign of a
zero is checked only where the intrinsic defines it.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/min-max-intrinsics.ll` is hand-written AIR, and `min-max-intrinsics.metallib`
wraps it in the MTLB container Iridium reads:

    llvm-as-19 shadersrc/min-max-intrinsics.ll -o min-max-intrinsics.air
    ../air-ops/make-metallib.py min-max-intrinsics.air min-max-intrinsics.metallib kernel:min_max
