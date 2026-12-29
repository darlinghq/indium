<!-- Copyright (C) 2026 Lubos Dolezel -->

# Explicit interpolation readback

The fragment functions come from `interpolant-3.2.metallib`. The float4 input uses the fixture's vertex function. The other input types use the same positions and vertex values with matching varying types, as required by the Metal stage interface. The host compares center, centroid, offset and sample values at one and four samples. Authored AIR calls exercise offsets of zero, half a pixel and fifteen sixteenths of a pixel along each axis.
