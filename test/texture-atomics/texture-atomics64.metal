// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
kernel void a64(texture2d<ulong,access::read_write> t [[texture(0)]], const device ulong* a [[buffer(1)]], uint2 id [[thread_position_in_grid]]) { t.atomic_max(id,ulong4(a[id.x])); t.atomic_min(id,ulong4(a[id.x]+1)); }
