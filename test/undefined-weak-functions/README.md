# undefined-weak-functions

A kernel that calls a function declared as an undefined weak symbol (`extern_weak`) in the `air.externally_defined`
section, as AIR declares a function that a runtime may provide. The kernel tests the function's address against null
and loads the value itself when the function is not there. No library defines such a function, so its address is
null, as an undefined weak symbol's is: the translation folds the test and drops the call, and every thread loads the
value itself, which the host checks. `refused/unguarded-call.metallib` calls the function without testing it, which
would be a call through a null address; the translation refuses it and says why.

`undefined-weak-functions.metallib` and `refused/unguarded-call.metallib` are built from the hand-written AIR next to
them:

    llvm-as-19 shadersrc/undefined-weak-functions.ll -o undefined-weak-functions.air
    ../air-ops/make-metallib.py undefined-weak-functions.air undefined-weak-functions.metallib kernel:guarded_call
    llvm-as-19 refused/unguarded-call.ll -o unguarded-call.air
    ../air-ops/make-metallib.py unguarded-call.air refused/unguarded-call.metallib kernel:unguarded_call

Provenance: written for this test from the LLVM Language Reference (`extern_weak` linkage: the address of an
undefined weak symbol is null). The x86sim project's translator notes (metal2vulkan 1b5fc208) mention a function in
`air.externally_defined` declared `extern_weak`; they give no meaning for it, and none is assumed here. The function
name in the test is made up.
