# force-not-checked-load

Pins a quirk (see `lowerForceNotCheckedLoads` in `src/iridium/air.cpp`): a module may call
`mtl.force_not_checked.load.<type>.p<N>`, declared `extern_weak` in its `air.externally_defined` section, without
testing that it is defined. Iridium translates each call as a plain load of `<type>` from the pointer argument in
address space `N`, and a test of the function's address against null as "defined". The kernel loads an `i64` from
device memory, a `float` from constant memory and a `float2` from device memory through it, and stores whether the
function's address is null; the host checks every value. `refused/mismatched-type.metallib` declares
`mtl.force_not_checked.load.i32.p1` as returning an `i64`: the name and the type disagree, so the declaration is left
alone and the unguarded call is refused.

    llvm-as-19 shadersrc/force-not-checked-load.ll -o force-not-checked-load.air
    ../air-ops/make-metallib.py force-not-checked-load.air force-not-checked-load.metallib kernel:force_not_checked
    llvm-as-19 refused/mismatched-type.ll -o mismatched-type.air
    ../air-ops/make-metallib.py mismatched-type.air refused/mismatched-type.metallib kernel:mismatched_type

Provenance: hand-written AIR. The behaviour is an inference from the symbol name only, approved by the maintainer
(2026-12-24): the iOS Simulator runtime's Metal libraries call this function without a guard, which was learned only
from the translator's error message while translating them as opaque input; nothing else was read from them.
