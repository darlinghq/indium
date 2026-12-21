# Fragment point coordinate

`[[point_coord]]` is the Metal Shading Language attribute that gives a fragment function the position
of the fragment within the point being rasterized, as a `float2`. In AIR it is a function parameter
with the `air.point_coord` kind. It maps to the Vulkan `PointCoord` built-in.

`point-coord-module.cpp` authors a fragment function with such a parameter through the LLVM C API
and translates it. `check.sh` validates the SPIR-V with `spirv-val`, checks that the coordinate comes
from the `PointCoord` built-in, and checks that a parameter of another type (`float3`, a scalar) is
refused. Before the kind was handled the translation failed with `unsupported LLVM value kind 0`.

```sh
c++ -std=c++17 "-DHOST_LLVM_LIBNAME=\"libLLVM.so\"" -Iinclude -Iprivate-include test/point-coord/point-coord-module.cpp src/iridium/spirv.cpp src/iridium/dynamic-llvm.cpp -ldl -lLLVM -o /tmp/point-coord-module
test/point-coord/check.sh /tmp/point-coord-module /tmp/point-coord-out
```
