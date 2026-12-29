<!-- Copyright (C) 2026 Lubos Dolezel -->

# Mesh and object AIR

The fixtures come from `fixtures/mesh.metal` and `fixtures/mesh-extra.metal`, source owned by this project and compiled by Apple's public Metal compiler.
Each entry is translated separately because Vulkan requires one mesh output topology per SPIR-V module. The tests validate
the object stage and the triangle, line and point mesh stages for Vulkan 1.3. They also check that the mesh output count
precedes every ordinary store and that an early-return function has one terminal return.
