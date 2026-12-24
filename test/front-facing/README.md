# front-facing

Fragment functions colour a fragment by their `front_facing` argument, and a triangle is drawn with each
front-facing winding. One function takes the argument as an `i8` and tests its low bit, the other as an `i1`.

The Vulkan builtin is a boolean. The translation used to load it as one and hand that boolean to the function
whatever the argument's type was, so a function that takes it as a byte applied an integer `and` to a boolean.
spirv-val rejects that module, and NVIDIA's compiler crashed while building such a pipeline. The argument is now
converted to 1 or 0 of its own integer type.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/front-facing.ll` is hand-written AIR, and `front-facing.metallib` wraps it
in the MTLB container Iridium reads:

    llvm-as-19 shadersrc/front-facing.ll -o front-facing.air
    ../air-ops/make-metallib.py front-facing.air front-facing.metallib vertex:cover fragment:byte_front_facing fragment:bool_front_facing
