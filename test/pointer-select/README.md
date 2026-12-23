# pointer-select

A compiler may turn `device int* p = c ? a : b;` into an LLVM `select` between two `ptr addrspace(1)` values. The check
authors kernels that read through such a pointer, the two addresses being buffer arguments, or one of them loaded from
a buffer, translates them, validates the SPIR-V for Vulkan 1.3 and expects an `OpSelect` between physical storage
buffer pointers. A select with a texture argument as an operand must be refused.

Before Iridium handled pointer selects, a library that used one failed to load with "cannot resolve pointee of opaque
pointer (addrspace 1)".
