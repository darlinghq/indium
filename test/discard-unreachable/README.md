# discard-unreachable

Fragment functions discard fragments in a block that ends in `unreachable` after the `air.discard_fragment` call,
as compiled AIR does, and colour the other fragments: once from a plain selection, once from a selection nested in
another whose other path merges with the outer one, and once from inside a loop.

The translation of the discard ends the SPIR-V block (OpKill), and the block left the function at no exit. The
control flow passes treated it as a dead end, so a selection that branched to it was given no merge block, or
shared its merge block with the selection around it. spirv-val rejected all three modules ("Selection must be
structured"). Blocks that end in `unreachable` now end in a return before the passes run, so the discarding path
is merged like any other, and phis take no operand from a block that discards, since that block branches nowhere.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/discard-unreachable.ll` is hand-written AIR, and
`discard-unreachable.metallib` wraps it in the MTLB container Iridium reads:

    llvm-as-19 shadersrc/discard-unreachable.ll -o discard-unreachable.air
    ../air-ops/make-metallib.py discard-unreachable.air discard-unreachable.metallib vertex:cover fragment:simple fragment:nested fragment:inloop
