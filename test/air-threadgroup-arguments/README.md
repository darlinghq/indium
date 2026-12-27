# air-threadgroup-arguments

Threadgroup memory arguments (`threadgroup T* p [[threadgroup(n)]]`) of kernels in a compiled library. AIR describes
such an argument like a buffer, with the address space of threadgroup memory. The kernels also have a buffer with the
same index, which is an index of another table, so a translation that takes the argument for that buffer gives wrong
results or writes over the buffer. `../threadgroup-arguments` is the same for libraries translated by mslc.

- `reverse`: the length set for each dispatch, over several threadgroups.
- `pair`: two arguments with elements of different sizes, declared out of index order.
- `reduce`: structures; the parameters in the buffer with the argument's index stay as they are.
- `bytes`, `components`: memory that is reached as elements of two different types.
- `count`: atomic functions.
- `choose`: one of two arguments chosen at run time.

`air-threadgroup-arguments.metallib` is built from `shadersrc/air-threadgroup-arguments.metal` with Apple's Metal
compiler:

    xcrun metal -std=macos-metal2.4 air-threadgroup-arguments.metal -o air-threadgroup-arguments.metallib

Skips (prints SKIP, exits 0) when there is no Vulkan device.
