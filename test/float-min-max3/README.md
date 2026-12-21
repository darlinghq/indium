# Floating-point min3, max3 and median3

`fmin3`, `fmax3` and `fmedian3` are Metal Shading Language functions on three floating-point scalars or
vectors; the fast and precise variants are the same functions with a different accuracy contract. In AIR they
are calls to `air.fmin3.f32`, `air.fast_fmax3.v4f32`, `air.fmedian3.f32` and so on. Before they were
handled the translation of a library that used one failed with `Unsupported function call`.

`float-min-max3.cpp` authors a fragment function that calls them through the LLVM C API and translates it.
`check.sh` validates the SPIR-V with `spirv-val` and counts the `FMin` and `FMax` instructions.

```sh
c++ -std=c++17 "-DHOST_LLVM_LIBNAME=\"libLLVM.so\"" -Iinclude -Iprivate-include test/float-min-max3/float-min-max3.cpp src/iridium/spirv.cpp src/iridium/dynamic-llvm.cpp -ldl -lLLVM -o /tmp/float-min-max3
test/float-min-max3/check.sh /tmp/float-min-max3 /tmp/float-min-max3-out
```
