# switch-cfg

Compute kernels whose control flow branches with an LLVM `switch`: cases that meet in a phi, a case that falls
into the next case's block, cases that share a block with the default as the merge block, a switch in one arm of
a conditional branch, a switch in a loop body, cases that return on their own and a switch whose default is
unreachable. Each thread writes the value its case selects, and the host compares the results with them.

A switch that survives into translation has no SPIR-V lowering of its own, and the structurizer that gives
each selection its merge block does not handle switch terminators, so a switch that reached it could be
replaced by a branch on an undefined condition. The fall-through kernel showed that: every thread wrote 0.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/switch-cfg.ll` is hand-written AIR, and `switch-cfg.metallib` wraps it in
the MTLB container Iridium reads:

    llvm-as-19 shadersrc/switch-cfg.ll -o switch-cfg.air
    ../air-ops/make-metallib.py switch-cfg.air switch-cfg.metallib kernel:switch_phi kernel:switch_fallthrough kernel:switch_shared kernel:switch_nested kernel:switch_loop kernel:switch_returns kernel:switch_unreachable_default
