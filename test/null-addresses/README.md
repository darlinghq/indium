# null-addresses

A kernel that chooses between device addresses and null: with a PHI, with a select and with a loop PHI whose first
value is null. It compares the results with null and reads through the ones that are not null. SPIR-V has no null
constant of a physical pointer type, so Iridium converts the integer 0 to an address once at the start of the
function, where the value dominates every use, the incoming values of PHIs included. Pointer comparisons compare
the addresses as integers.

`null-addresses.metallib` is built from the hand-written `shadersrc/null-addresses.ll`:

    llvm-as-19 shadersrc/null-addresses.ll -o null-addresses.air
    ../air-ops/make-metallib.py null-addresses.air null-addresses.metallib kernel:pick

Provenance: the kernel is written for this test from the Metal Shading Language specification (device pointers and
`nullptr`) and the LLVM language reference (`null`, `phi`, `select`, `icmp` on pointers).
